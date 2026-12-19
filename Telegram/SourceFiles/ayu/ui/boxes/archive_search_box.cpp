#include "ayu/ui/boxes/archive_search_box.h"

#include "ayu/data/messages_storage.h"
#include "ayu/utils/telegram_helpers.h"
#include "base/timer.h"
#include "base/unixtime.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "settings.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/multi_select.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"

#include "styles/style_layers.h"
#include "styles/style_widgets.h"

#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QUrl>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkProxy>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

namespace AyuArchive {
namespace {

constexpr auto kConfigMaxSize = qint64(64 * 1024);
constexpr auto kChannelShift = int64(1'000'000'000'000);
constexpr auto kSearchDelay = crl::time(300);
constexpr auto kRequestTimeout = 15000;
constexpr auto kPageSize = 30;
constexpr auto kQueryLimit = 200;
constexpr auto kTextLines = 3;
constexpr auto kSnippetLength = 300;
constexpr auto kSnippetBefore = 40;
constexpr auto kOpenInterval = crl::time(200);
constexpr auto kOpenAttempts = 5;

struct Config {
	QString url;
	QByteArray key;
};

struct Entry {
	PeerId peerId = 0;
	MsgId id = 0;
	QString chat;
	QString sender;
	QString text;
	TimeId date = 0;
	bool deleted = false;
};

[[nodiscard]] std::optional<Config> ReadConfig(
		not_null<Main::Session*> session) {
	auto file = QFile(cWorkingDir() + u"tdata/archive.json"_q);
	if (!file.open(QIODevice::ReadOnly) || file.size() > kConfigMaxSize) {
		return std::nullopt;
	}
	const auto object = QJsonDocument::fromJson(file.readAll()).object();
	auto result = Config{
		.url = object.value(u"url"_q).toString().trimmed(),
		.key = object.value(u"key"_q).toString().trimmed().toLatin1(),
	};
	while (result.url.endsWith('/')) {
		result.url.chop(1);
	}
	const auto url = QUrl(result.url, QUrl::StrictMode);
	// Private chat message ids are different for each account.
	const auto user = object.value(u"user"_q).toInteger();
	// Plain http only to an SSH tunnel on this computer.
	const auto tunnel = (url.scheme() == u"http"_q)
		&& (url.host() == u"127.0.0.1"_q);
	if (!url.isValid()
		|| (url.scheme() != u"https"_q && !tunnel)
		|| url.host().isEmpty()
		|| url.hasQuery()
		|| url.hasFragment()
		|| result.key.isEmpty()
		|| (user != getBareID(session->user()))) {
		return std::nullopt;
	}
	return result;
}

// The archive uses Bot API ids: 123 user, -123 group, -1000000000123 channel.
[[nodiscard]] PeerId PeerFromArchive(int64 id) {
	return (id > 0)
		? peerFromUser(UserId(BareId(id)))
		: (id < -kChannelShift)
		? peerFromChannel(ChannelId(BareId(-id - kChannelShift)))
		: peerFromChat(ChatId(BareId(-id)));
}

[[nodiscard]] int64 PeerToArchive(not_null<PeerData*> peer) {
	const auto bare = int64(getBareID(peer));
	return peer->isChannel()
		? (-kChannelShift - bare)
		: peer->isChat()
		? -bare
		: bare;
}

[[nodiscard]] Entry ParseEntry(const QJsonObject &object) {
	const auto string = [&](const QString &key) {
		return object.value(key).toString();
	};
	const auto media = string(u"media_type"_q);
	const auto old = string(u"old_text"_q);
	auto result = Entry{
		.peerId = PeerFromArchive(object.value(u"chat_id"_q).toInteger()),
		.id = MsgId(object.value(u"msg_id"_q).toInteger()),
		.chat = string(u"chat_title"_q),
		.sender = object.value(u"out"_q).toInt()
			? QString::fromUtf8("Вы")
			: string(u"sender_name"_q),
		.text = string(u"text"_q),
		.date = TimeId(object.value(u"date"_q).toInteger()),
		.deleted = (object.value(u"deleted_at"_q).toInteger() > 0),
	};
	if (result.chat.isEmpty()) {
		result.chat = QString::fromUtf8("Без названия");
	}
	if (!media.isEmpty()) {
		result.text = ('[' + media + u"] "_q + result.text).trimmed();
	}
	if (!old.isEmpty()) {
		result.text = QString::fromUtf8("Прежняя версия: ")
			+ old
			+ u"\n\n"_q
			+ result.text;
	}
	return result;
}

// Keeps the length, so positions are the same in the original text.
[[nodiscard]] QString Fold(QString text) {
	for (auto &ch : text) {
		ch = ch.toLower();
		if (ch == QChar(0x0451)) { // Same as on the server.
			ch = QChar(0x0435);
		}
	}
	return text;
}

[[nodiscard]] std::pair<int, int> FindTerm(
		const QString &folded,
		const QStringList &terms,
		int from) {
	auto position = -1;
	auto length = 0;
	for (const auto &term : terms) {
		const auto found = int(folded.indexOf(term, from));
		if (found >= 0
			&& (position < 0
				|| found < position
				|| (found == position && term.size() > length))) {
			position = found;
			length = int(term.size());
		}
	}
	return { position, length };
}

[[nodiscard]] TextWithEntities Highlighted(
		const QString &text,
		const QStringList &terms) {
	const auto folded = Fold(text);
	auto result = TextWithEntities();
	auto from = 0;
	while (true) {
		const auto [position, length] = FindTerm(folded, terms, from);
		if (position < 0) {
			break;
		}
		result.append(text.mid(from, position - from));
		result.append(Ui::Text::Colorized(text.mid(position, length)));
		from = position + length;
	}
	result.append(text.mid(from));
	return result;
}

[[nodiscard]] QString Snippet(
		const QString &full,
		const QStringList &terms) {
	const auto text = full.simplified();
	auto from = FindTerm(Fold(text), terms, 0).first - kSnippetBefore;
	if (from <= kSnippetBefore) {
		return text.left(kSnippetLength);
	} else if (text[from].isLowSurrogate()) {
		++from;
	}
	return Ui::kQEllipsis + text.mid(from, kSnippetLength);
}

[[nodiscard]] QString DeletedText() {
	return QString::fromUtf8("удалено");
}

class Row final : public Ui::RippleButton {
public:
	Row(QWidget *parent, const Entry &entry, const QStringList &terms);

	QString accessibilityName() override;

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;

private:
	[[nodiscard]] int textWidth(int outerWidth) const;

	const bool _deleted = false;
	const QString _date;
	Ui::Text::String _chat;
	Ui::Text::String _sender;
	Ui::Text::String _text = { 1 }; // Otherwise countHeight() ignores wrapping.

};

Row::Row(QWidget *parent, const Entry &entry, const QStringList &terms)
: RippleButton(parent, st::defaultRippleAnimation)
, _deleted(entry.deleted)
, _date(langDateTime(base::unixtime::parse(entry.date))) {
	_chat.setText(st::semiboldTextStyle, entry.chat, kPlainTextOptions);
	if (entry.sender != entry.chat) {
		_sender.setText(
			st::defaultTextStyle,
			entry.sender,
			kPlainTextOptions);
	}
	_text.setMarkedText(
		st::defaultTextStyle,
		Highlighted(Snippet(entry.text, terms), terms));
}

QString Row::accessibilityName() {
	return _chat.toString()
		+ u", "_q
		+ (_deleted ? (DeletedText() + u", "_q) : QString())
		+ _date
		+ u", "_q
		+ _text.toString();
}

int Row::textWidth(int outerWidth) const {
	return std::max(
		outerWidth - st::boxRowPadding.left() - st::boxRowPadding.right(),
		1);
}

int Row::resizeGetHeight(int newWidth) {
	const auto line = st::normalFont->height;
	return 2 * st::defaultVerticalListSkip
		+ st::semiboldFont->height
		+ (_sender.isEmpty() ? 0 : line)
		+ (_text.isEmpty()
			? 0
			: std::min(
				_text.countHeight(textWidth(newWidth)),
				kTextLines * line));
}

void Row::paintEvent(QPaintEvent *e) {
	auto p = Painter(this);
	const auto over = isOver() || isDown();
	p.fillRect(e->rect(), over ? st::windowBgOver : st::boxBg);
	paintRipple(p, 0, 0);

	const auto left = st::boxRowPadding.left();
	const auto available = textWidth(width());
	auto top = st::defaultVerticalListSkip;
	auto right = left + available;
	const auto paintRight = [&](const QString &text, const style::color &fg) {
		right -= st::normalFont->width(text);
		p.setFont(st::normalFont);
		p.setPen(fg);
		p.drawText(right, top + st::normalFont->ascent, text);
		right -= 2 * st::normalFont->spacew;
	};
	paintRight(_date, st::windowSubTextFg);
	if (_deleted) {
		paintRight(DeletedText(), st::attentionButtonFg);
	}
	p.setPen(st::windowBoldFg);
	_chat.drawElided(p, left, top, std::max(right - left, 1));
	top += st::semiboldFont->height;

	if (!_sender.isEmpty()) {
		p.setPen(st::windowActiveTextFg);
		_sender.drawElided(p, left, top, available);
		top += st::normalFont->height;
	}
	p.setPen(st::windowFg);
	_text.drawElided(p, left, top, available, kTextLines);
}

void ShowFullText(
		not_null<Window::SessionController*> controller,
		const Entry &entry) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		auto about = entry.sender.isEmpty()
			? QString()
			: (entry.sender + u", "_q);
		about += langDateTime(base::unixtime::parse(entry.date));
		if (entry.deleted) {
			about += u", "_q + DeletedText();
		}
		box->setTitle(rpl::single(entry.chat));
		box->setWidth(st::boxWideWidth);
		const auto info = box->addRow(
			object_ptr<Ui::FlatLabel>(box, about, st::boxLabel));
		info->setTextColorOverride(st::windowSubTextFg->c);
		box->addSkip(st::defaultVerticalListSkip);
		const auto text = box->addRow(
			object_ptr<Ui::FlatLabel>(box, entry.text, st::boxLabel));
		text->setSelectable(true);
		box->addButton(tr::lng_close(), [=] { box->closeBox(); });
	}));
}

// Deleted messages can be in the chat with a local id, see restoredDeleted().
[[nodiscard]] HistoryItem *FindItem(not_null<PeerData*> peer, MsgId id) {
	const auto owner = &peer->owner();
	if (const auto item = owner->message(peer, id)) {
		return item;
	} else if (peer->migrateTo()) {
		return nullptr;
	} else if (const auto history = owner->historyLoaded(peer)) {
		for (const auto &[localId, realId]
			: history->restoredDeleted().realIdByLocal) {
			if (realId == id) {
				if (const auto item = owner->message(peer, localId)) {
					return item;
				}
			}
		}
	}
	return nullptr;
}

struct State {
	QNetworkAccessManager network;
	QNetworkReply *reply = nullptr;
	base::Timer searchTimer;
	QString query;
	QStringList terms;
	int offset = 0;
	bool finished = true;

	base::Timer openTimer;
	Entry opening;
	int openAttempts = 0;
};

void SearchBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller,
		const Config &config,
		PeerData *peer) {
	const auto state = box->lifetime().make_state<State>();
	state->network.setProxy(QNetworkProxy(QNetworkProxy::NoProxy));

	box->setTitle(rpl::single(QString::fromUtf8("Поиск по архиву")));
	box->setWidth(st::boxWideWidth);
	box->setMaxHeight(st::boxMaxListHeight);
	box->setMinHeight(st::boxMaxListHeight);

	const auto top = box->setPinnedToTopContent(
		object_ptr<Ui::VerticalLayout>(box));
	const auto field = top->add(object_ptr<Ui::MultiSelect>(
		top,
		st::defaultMultiSelect,
		rpl::single(QString::fromUtf8("Слово или часть слова"))));
	const auto addFilter = [&](const char *text, bool checked) {
		return top->add(
			object_ptr<Ui::Checkbox>(
				top,
				QString::fromUtf8(text),
				checked,
				st::defaultBoxCheckbox),
			st::boxRowPadding + QMargins(
				0,
				st::defaultVerticalListSkip,
				0,
				st::defaultVerticalListSkip));
	};
	const auto onlyChat = peer
		? addFilter("Только этот чат", true)
		: nullptr;
	const auto onlyDeleted = addFilter("Только удалённые", false);

	const auto list = box->addRow(
		object_ptr<Ui::VerticalLayout>(box),
		style::margins());
	const auto status = box->addRow(
		object_ptr<Ui::FlatLabel>(box, QString(), st::boxLabel),
		st::boxRowPadding + QMargins(
			0,
			st::defaultVerticalListSkip,
			0,
			st::defaultVerticalListSkip));
	status->setTextColorOverride(st::windowSubTextFg->c);

	const auto jump = [=](not_null<HistoryItem*> item) {
		const auto window = controller; // The box may be destroyed.
		box->closeBox();
		window->showMessage(item);
	};
	state->openTimer.setCallback([=] {
		const auto entry = state->opening;
		const auto from = controller->session().data().peerLoaded(
			entry.peerId);
		if (const auto item = from ? FindItem(from, entry.id) : nullptr) {
			state->openTimer.cancel();
			jump(item);
		} else if (!from || !--state->openAttempts) {
			state->openTimer.cancel();
			ShowFullText(controller, entry);
		}
	});
	const auto open = [=](const Entry &entry) {
		state->openTimer.cancel();
		const auto from = controller->session().data().peerLoaded(
			entry.peerId);
		if (const auto item = from ? FindItem(from, entry.id) : nullptr) {
			jump(item);
		} else if (!from || (entry.deleted && from->migrateTo())) {
			ShowFullText(controller, entry);
		} else if (entry.deleted) {
			AyuMessages::restoreDeletedMessages(from->owner().history(from));
			state->opening = entry;
			state->openAttempts = kOpenAttempts;
			state->openTimer.callEach(kOpenInterval);
		} else {
			const auto window = controller;
			const auto id = entry.id;
			box->closeBox();
			window->showPeerHistory(
				from,
				Window::SectionShow::Way::ClearStack,
				id);
		}
	};

	const auto cancel = [=] {
		state->searchTimer.cancel();
		if (const auto reply = base::take(state->reply)) {
			reply->abort();
			reply->deleteLater();
		}
	};
	const auto load = [=] {
		status->setText(QString::fromUtf8("Ищу…"));
		auto url = config.url
			+ u"/api/search?limit=%1&offset=%2"_q
				.arg(kPageSize)
				.arg(state->offset);
		if (onlyChat && onlyChat->checked()) {
			url += u"&chat="_q + QString::number(PeerToArchive(peer));
		}
		if (onlyDeleted->checked()) {
			url += u"&deleted=1"_q;
		}
		url += u"&q="_q
			+ QString::fromLatin1(QUrl::toPercentEncoding(state->query));

		auto request = QNetworkRequest(QUrl(url));
		request.setRawHeader("X-Archive-Key", config.key);
		request.setTransferTimeout(kRequestTimeout);
		request.setAttribute(
			QNetworkRequest::RedirectPolicyAttribute,
			QNetworkRequest::ManualRedirectPolicy); // Don't leak the key.
		const auto reply = state->network.get(request);
		state->reply = reply;
		QObject::connect(reply, &QNetworkReply::finished, box.get(), [=] {
			if (state->reply != reply) {
				return; // Cancelled.
			}
			state->reply = nullptr;
			reply->deleteLater();

			const auto code = reply->attribute(
				QNetworkRequest::HttpStatusCodeAttribute).toInt();
			const auto document = QJsonDocument::fromJson(reply->readAll());
			if (reply->error() != QNetworkReply::NoError
				|| code != 200
				|| !document.isArray()) {
				state->finished = true;
				status->setText((code == 401)
					? QString::fromUtf8("Сервер не принял ключ архива.")
					: QString::fromUtf8(
						"Сервер архива недоступен. Enter — повторить."));
				return;
			}
			const auto array = document.array();
			for (const auto &value : array) {
				const auto entry = ParseEntry(value.toObject());
				const auto row = list->add(
					object_ptr<Row>(list, entry, state->terms));
				row->setClickedCallback([=] { open(entry); });
			}
			state->offset += int(array.size());
			state->finished = (array.size() < kPageSize);
			status->setText(state->offset
				? QString()
				: QString::fromUtf8("Ничего не найдено."));
		});
	};
	const auto search = [=] {
		cancel();
		state->openTimer.cancel();
		state->finished = true; // Clearing scrolls the list, don't load more.
		list->clear();
		box->scrollToY(0);
		state->offset = 0;
		state->finished = state->query.isEmpty();
		if (state->finished) {
			status->setText(QString());
		} else {
			load();
		}
	};
	state->searchTimer.setCallback(search);

	field->setQueryChangedCallback([=](const QString &query) {
		const auto now = query.trimmed().left(kQueryLimit);
		if (state->query == now) {
			return;
		}
		cancel();
		state->openTimer.cancel();
		state->query = now;
		state->terms = Fold(now).split(' ', Qt::SkipEmptyParts);
		state->finished = true; // Don't load more for the previous query.
		state->searchTimer.callOnce(kSearchDelay);
	});
	field->setSubmittedCallback([=](Qt::KeyboardModifiers) { search(); });
	onlyDeleted->checkedChanges(
	) | rpl::on_next([=](bool) { search(); }, onlyDeleted->lifetime());
	if (onlyChat) {
		onlyChat->checkedChanges(
		) | rpl::on_next([=](bool) { search(); }, onlyChat->lifetime());
	}

	box->setInitScrollCallback([=] {
		box->scrolls() | rpl::on_next([=] {
			const auto left = box->verticalLayout()->height()
				- box->scrollTop()
				- box->scrollHeight();
			if (!state->reply
				&& !state->finished
				&& left < box->scrollHeight()) {
				load();
			}
		}, box->lifetime());
	});
	box->setFocusCallback([=] { field->setInnerFocus(); });
	box->addButton(tr::lng_close(), [=] { box->closeBox(); });
}

} // namespace

bool Available(not_null<Main::Session*> session) {
	return ReadConfig(session).has_value();
}

void ShowSearch(
		not_null<Window::SessionController*> controller,
		PeerData *peer) {
	if (const auto config = ReadConfig(&controller->session())) {
		controller->show(Box(SearchBox, controller, *config, peer));
	}
}

} // namespace AyuArchive

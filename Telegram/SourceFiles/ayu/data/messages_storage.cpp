// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/data/messages_storage.h"

#include "api/api_text_entities.h"
#include "ayu/ayu_settings.h"
#include "ayu/data/ayu_database.h"
#include "ayu/utils/ayu_mapper.h"
#include "ayu/utils/telegram_helpers.h"
#include "base/unixtime.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_document.h"
#include "data/data_forum_topic.h"
#include "data/data_media_types.h"
#include "data/data_photo.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "settings.h"
#include "ui/image/image_location_factory.h"
#include "ui/image/image_prepare.h"
#include "ui/text/text_utilities.h"

#include <QtCore/QBuffer>
#include <QtCore/QCryptographicHash>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtGui/QImageReader>

namespace AyuMessages {
namespace {

constexpr auto kRestoreDeletedLimit = 1000;
constexpr auto kRestoreDeletedInterval = 30 * crl::time(1000);
constexpr auto kRestoreDeletedTimeout = 600 * crl::time(1000);

// Photos are kept as compressed bytes, the rest is shown as files from disk.
constexpr auto kRestorePhotosBytesLimit = int64(64 * 1024 * 1024);
constexpr auto kRestorePhotoFileLimit = int64(20 * 1024 * 1024);
constexpr auto kRestorePhotoKeepLimit = int64(1024 * 1024);
constexpr auto kRestorePhotoSide = 1280;
constexpr auto kRestoreThumbSide = 320;
constexpr auto kRestoreBlankThumbSide = 40;
constexpr auto kRestoreStickerSide = 512;
constexpr auto kRestoreMaxSide = 10000;
constexpr auto kRestoreMaxWaveform = 1024;

// Values of AyuMessageBase::documentType, filled by the archive server.
enum class SavedType {
	None = 0,
	Photo = 1,
	Video = 2,
	Round = 3,
	Voice = 4,
	Audio = 5,
	Sticker = 6,
	File = 7,
	Gif = 8,
};

struct SavedMedia {
	ImageWithLocation photo;
	ImageWithLocation thumbnail;
	Core::FileLocation file;
	QVector<MTPDocumentAttribute> attributes;
	QString mime;
	QString performer;
	uint64 id = 0;

	[[nodiscard]] bool valid() const {
		return photo.location.valid() || !file.isEmpty();
	}
};

struct SavedMessage {
	AyuMessageBase message;
	SavedMedia media;
};

template <typename DerivedMessage>
[[nodiscard]] std::vector<AyuMessageBase> ConvertToBase(
		const std::vector<DerivedMessage> &messages) {
	auto based = std::vector<AyuMessageBase>();
	based.reserve(messages.size());
	for (const auto &msg : messages) {
		based.push_back(static_cast<AyuMessageBase>(msg));
	}
	return based;
}

[[nodiscard]] ID SessionUserId(not_null<Main::Session*> session) {
	return ID(session->userId().bare & PeerId::kChatTypeMask);
}

[[nodiscard]] TextWithEntities MessageText(
		not_null<Main::Session*> session,
		const AyuMessageBase &message) {
	auto result = tr::marked(QString::fromStdString(message.text));
	result.entities = Api::EntitiesFromMTP(
		session,
		AyuMapper::deserializeTextWithEntities(message.textEntities).v);
	return result;
}

void Map(not_null<HistoryItem*> item, AyuMessageBase &message) {
	const auto userId = SessionUserId(&item->history()->session());

	message.userId = userId;
	message.dialogId = getDialogIdFromPeer(item->history()->peer);
	message.groupedId = item->groupId().raw();
	message.peerId = item->history()->peer->id.value & PeerId::kChatTypeMask;
	message.fromId = item->from()->id.value & PeerId::kChatTypeMask;
	if (item->topic()) {
		message.topicId = item->topicRootId().bare;
	} else {
		message.topicId = 0;
	}
	message.messageId = item->id.bare;
	message.date = item->date();
	message.flags = AyuMapper::mapItemFlagsToMTPFlags(item);

	if (const auto edited = item->Get<HistoryMessageEdited>()) {
		message.editDate = edited->date;
	} else {
		message.editDate = base::unixtime::now();
	}

	message.views = item->viewsCount();
	message.fwdFlags = 0;
	message.fwdFromId = 0;
	// message.fwdName
	message.fwdDate = 0;
	// message.fwdPostAuthor
	if (const auto msgsigned = item->Get<HistoryMessageSigned>()) {
		message.postAuthor = msgsigned->author.toStdString();
	}
	message.replyFlags = 0;
	message.replyMessageId = 0;
	message.replyPeerId = 0;
	message.replyTopId = 0;
	message.replyForumTopic = false;
	// message.replySerialized
	// message.replyMarkupSerialized
	message.entityCreateDate = base::unixtime::now();

	auto serializedText = AyuMapper::serializeTextWithEntities(item);
	message.text = std::move(serializedText.first);
	message.textEntities = std::move(serializedText.second);

	// todo: implement mapping
	message.mediaPath = "/";
	// message.hqThumbPath
	message.documentType = 0; // document type none
	// message.documentSerialized
	// message.thumbsSerialized
	// message.documentAttributesSerialized
	// message.mimeType
}

[[nodiscard]] bool HasSavedMedia(const AyuMessageBase &message) {
	return (message.documentType > int(SavedType::None))
		&& (message.documentType <= int(SavedType::Gif))
		&& (message.mediaPath.size() > 1);
}

// The path comes from the database, never leave tdata/saved_media by it.
[[nodiscard]] QString SavedMediaPath(const std::string &relative) {
	const auto path = QString::fromStdString(relative);
	if (!path.startsWith(u"saved_media/"_q)
		|| path.contains(u".."_q)
		|| path.contains(QChar(u'\\'))
		|| path.contains(QChar(u':'))) {
		return QString();
	}
	const auto tdata = cWorkingDir() + u"tdata/"_q;
	const auto root = QFileInfo(
		tdata + u"saved_media"_q).canonicalFilePath();
	const auto result = QFileInfo(tdata + path).canonicalFilePath();
	return (!root.isEmpty()
		&& result.startsWith(root + u"/"_q)
		&& QFileInfo(result).isFile())
		? result
		: QString();
}

// The same on each launch, so that generated previews are reused in cache.
// Server ids never have the highest bit set.
[[nodiscard]] uint64 SavedMediaId(const std::string &relative) {
	const auto hash = QCryptographicHash::hash(
		QByteArray::fromStdString(relative),
		QCryptographicHash::Md5);
	auto result = uint64();
	memcpy(&result, hash.constData(), sizeof(result));
	return result | (1ULL << 63);
}

[[nodiscard]] ImageWithLocation ReadSavedPhoto(const QString &path) {
	auto file = QFile(path);
	if (file.size() > kRestorePhotoFileLimit
		|| !file.open(QIODevice::ReadOnly)) {
		return {};
	}
	auto bytes = file.readAll();
	const auto size = [&] {
		auto buffer = QBuffer(&bytes);
		auto reader = QImageReader(&buffer);
		return (reader.canRead() && !Images::IsSvgFormat(reader.format()))
			? reader.size()
			: QSize();
	}();
	if (size.isEmpty()) {
		return {};
	}
	const auto large = (bytes.size() > kRestorePhotoKeepLimit)
		|| (std::max(size.width(), size.height()) > PhotoData::SideLimit());

	// The header could be fine while the rest of the file is broken.
	const auto image = Images::Read({
		.content = bytes,
		.maxSize = (large
			? QSize(kRestorePhotoSide, kRestorePhotoSide)
			: QSize()),
		.forceOpaque = true,
	}).image;
	if (image.isNull()) {
		return {};
	} else if (large) {
		auto result = Images::FromImageInMemory(image, "JPG");
		result.preloaded = QImage();
		return result;
	}
	return ImageWithLocation{
		.location = ImageLocation(
			DownloadLocation{ InMemoryLocation{ bytes } },
			size.width(),
			size.height()),
		.bytes = bytes,
		.bytesCount = int(bytes.size()),
	};
}

[[nodiscard]] ImageWithLocation ReadSavedThumbnail(
		const std::string &relative,
		QSize fallback) {
	const auto path = SavedMediaPath(relative);
	auto image = path.isEmpty()
		? QImage()
		: Images::Read({
			.path = path,
			.maxSize = QSize(kRestoreThumbSide, kRestoreThumbSide),
			.forceOpaque = true,
		}).image;
	if (image.isNull() && !fallback.isEmpty()) {
		// Videos take the aspect ratio from the thumbnail.
		image = QImage(
			fallback.scaled(
				kRestoreBlankThumbSide,
				kRestoreBlankThumbSide,
				Qt::KeepAspectRatio).expandedTo(QSize(1, 1)),
			QImage::Format_RGB32);
		image.fill(Qt::black);
	}
	auto result = Images::FromImageInMemory(image, "JPG");
	result.preloaded = QImage();
	return result;
}

// Reads files, must be called not from the main thread.
[[nodiscard]] SavedMedia ReadSavedMedia(
		const AyuMessageBase &message,
		int64 &photosBytesLeft) {
	if (!HasSavedMedia(message)) {
		return {};
	}
	const auto path = SavedMediaPath(message.mediaPath);
	if (path.isEmpty()) {
		return {};
	}
	auto result = SavedMedia();
	result.id = SavedMediaId(message.mediaPath);

	const auto type = SavedType(message.documentType);
	if (type == SavedType::Photo && photosBytesLeft > 0) {
		result.photo = ReadSavedPhoto(path);
		photosBytesLeft -= result.photo.bytesCount;
		return result;
	}

	// Photos above the limit are shown as image files.
	result.file = Core::FileLocation(path);
	if (result.file.isEmpty() || !result.file.size) {
		return {};
	}
	result.mime = QString::fromStdString(message.mimeType);

	const auto &serialized = message.documentAttributesSerialized;
	const auto json = QJsonDocument::fromJson(
		QByteArray(serialized.data(), int(serialized.size()))).object();
	const auto side = [&](const QString &key) {
		return std::clamp(json.value(key).toInt(), 0, kRestoreMaxSide);
	};
	const auto string = [&](const QString &key) {
		return json.value(key).toString();
	};
	const auto duration = std::clamp(
		json.value(u"duration"_q).toDouble(),
		0.,
		7. * 86400.);
	auto size = QSize(side(u"w"_q), side(u"h"_q));
	const auto isVideo = (type == SavedType::Video)
		|| (type == SavedType::Gif)
		|| (type == SavedType::Round);
	if (isVideo && size.isEmpty()) {
		size = QSize(kRestoreThumbSide, kRestoreThumbSide);
	}
	result.thumbnail = ReadSavedThumbnail(
		message.hqThumbPath,
		isVideo ? size : QSize());
	if (type == SavedType::Sticker && size.isEmpty()) {
		// Without the dimensions it would be shown as a file.
		size = QImageReader(path).size();
		if (size.isEmpty()) {
			size = QSize(
				result.thumbnail.location.width(),
				result.thumbnail.location.height());
		}
		size = size.isEmpty()
			? QSize(kRestoreStickerSide, kRestoreStickerSide)
			: size.scaled(
				kRestoreStickerSide,
				kRestoreStickerSide,
				Qt::KeepAspectRatio);
	}

	auto &attributes = result.attributes;
	auto name = string(u"name"_q);
	if (isVideo) {
		using Flag = MTPDdocumentAttributeVideo::Flag;
		attributes.push_back(MTP_documentAttributeVideo(
			MTP_flags(Flag::f_supports_streaming
				| ((type == SavedType::Round)
					? Flag::f_round_message
					: Flag())
				| ((type == SavedType::Gif) ? Flag::f_nosound : Flag())),
			MTP_double(duration),
			MTP_int(size.width()),
			MTP_int(size.height()),
			MTPint(), // preload_prefix_size
			MTPdouble(), // video_start_ts
			MTPstring())); // video_codec
		if (type == SavedType::Gif) {
			attributes.push_back(MTP_documentAttributeAnimated());
		} else if (type == SavedType::Round) {
			name = QString();
		}
	} else if (type == SavedType::Voice) {
		using Flag = MTPDdocumentAttributeAudio::Flag;
		const auto waveform = QByteArray::fromHex(
			string(u"waveform"_q).toLatin1()).left(kRestoreMaxWaveform);
		attributes.push_back(MTP_documentAttributeAudio(
			MTP_flags(Flag::f_voice
				| (waveform.isEmpty() ? Flag() : Flag::f_waveform)),
			MTP_int(int(duration)),
			MTPstring(),
			MTPstring(),
			MTP_bytes(waveform)));
		name = QString();
	} else if (type == SavedType::Audio) {
		// The performer is set later, together with the title it would
		// start a request of the album cover to the server.
		using Flag = MTPDdocumentAttributeAudio::Flag;
		attributes.push_back(MTP_documentAttributeAudio(
			MTP_flags(Flag::f_title),
			MTP_int(int(duration)),
			MTP_string(string(u"title"_q)),
			MTPstring(),
			MTPbytes()));
		result.performer = string(u"performer"_q);
	} else {
		if (!size.isEmpty()) {
			attributes.push_back(MTP_documentAttributeImageSize(
				MTP_int(size.width()),
				MTP_int(size.height())));
		}
		if (type == SavedType::Sticker) {
			attributes.push_back(MTP_documentAttributeSticker(
				MTP_flags(0),
				MTP_string(string(u"alt"_q)),
				MTP_inputStickerSetEmpty(),
				MTPMaskCoords()));
			name = QString();
		} else if (name.isEmpty()) {
			name = QFileInfo(path).fileName();
		}
	}
	if (!name.isEmpty()) {
		attributes.push_back(MTP_documentAttributeFilename(MTP_string(name)));
	}
	return result;
}

[[nodiscard]] not_null<PhotoData*> CreateSavedPhoto(
		not_null<Data::Session*> owner,
		const SavedMedia &media,
		TimeId date) {
	return owner->photo(
		media.id,
		uint64(0),
		QByteArray(),
		date,
		0,
		false,
		QByteArray(),
		ImageWithLocation{},
		ImageWithLocation{},
		media.photo,
		ImageWithLocation{},
		ImageWithLocation{},
		crl::time(0));
}

[[nodiscard]] not_null<DocumentData*> CreateSavedDocument(
		not_null<Data::Session*> owner,
		const SavedMedia &media,
		TimeId date) {
	const auto result = owner->document(
		media.id,
		uint64(0),
		QByteArray(),
		date,
		media.attributes,
		media.mime,
		InlineImageLocation(),
		media.thumbnail,
		ImageWithLocation(), // videoThumbnail
		false, // isPremiumSticker
		0,
		media.file.size);
	result->setLocation(media.file);
	if (const auto song = result->song()) {
		song->performer = media.performer;
	}
	return result;
}

[[nodiscard]] HistoryItem *FindRestored(
		not_null<History*> history,
		MsgId realId) {
	for (const auto &[localId, id] : history->restoredDeleted().realIdByLocal) {
		if (id == realId) {
			const auto peerId = history->peer->id;
			if (const auto item = history->owner().message(peerId, localId)) {
				return item;
			}
		}
	}
	return nullptr;
}

[[nodiscard]] bool ShouldRestore(
		not_null<History*> history,
		const AyuMessageBase &message) {
	const auto peer = history->peer;
	const auto realId = MsgId(message.messageId);
	if (history->owner().message(peer, realId)) {
		return false;
	} else if (history->restoredDeleted().realIds.contains(realId)) {
		// The file could arrive after the text was already shown.
		const auto item = HasSavedMedia(message)
			? FindRestored(history, realId)
			: nullptr;
		return item && !item->media();
	}
	// Unknown topic, it would appear in General by mistake.
	return !peer->isForum()
		|| (message.topicId && peer->forumTopicFor(MsgId(message.topicId)));
}

void RestoreDeletedMessage(
		not_null<History*> history,
		const SavedMessage &saved) {
	const auto &message = saved.message;
	const auto &media = saved.media;
	if (!ShouldRestore(history, message)) {
		return;
	}
	const auto owner = &history->owner();
	const auto peer = history->peer;
	const auto realId = MsgId(message.messageId);
	auto &restored = history->restoredDeleted();
	if (restored.realIds.contains(realId)) {
		if (!media.valid()) {
			return;
		} else if (const auto was = FindRestored(history, realId)) {
			const auto wasId = was->id;
			was->destroy();
			restored.realIdByLocal.remove(wasId);
		}
	}

	const auto out = (message.flags & int(MTPDmessage::Flag::f_out)) != 0;
	const auto from = [&]() -> PeerData* {
		if (out && message.fromId == message.userId) {
			return history->session().user();
		} else if (peer->isUser()) {
			return peer;
		} else if (const auto user = owner->userLoaded(message.fromId)) {
			return user;
		} else if (const auto channel = owner->channelLoaded(message.fromId)) {
			return channel;
		}
		return owner->chatLoaded(message.fromId);
	}();
	auto flags = MessageFlag::Local | MessageFlag::HasFromId;
	if (out) {
		flags |= MessageFlag::Outgoing;
	}
	if (peer->isBroadcast()) {
		flags |= MessageFlag::Post;
	}
	const auto postAuthor = !message.postAuthor.empty()
		? QString::fromStdString(message.postAuthor)
		: from
		? QString()
		: u"ID %1"_q.arg(message.fromId);
	if (!postAuthor.isEmpty()) {
		flags |= MessageFlag::HasPostAuthor;
	}
	auto replyTo = FullReplyTo();
	if (message.topicId
		&& message.topicId != Data::ForumTopic::kGeneralId) {
		flags |= MessageFlag::HasReplyInfo;
		replyTo.messageId = FullMsgId(peer->id, MsgId(message.topicId));
		replyTo.topicRootId = MsgId(message.topicId);
	}

	const auto text = media.valid()
		? MessageText(&history->session(), message)
		: deletedMessageText(&history->session(), message);
	const auto localId = owner->nextLocalMessageId();
	restored.realIds.emplace(realId);
	restored.realIdByLocal.emplace(localId, realId);
	// A photo shown as a file can't be a part of an album with real photos.
	const auto grouped = media.photo.location.valid()
		|| (media.valid()
			&& message.documentType != int(SavedType::Photo));
	auto fields = HistoryItemCommonFields{
		.id = localId,
		.flags = flags,
		.from = from ? from->id : peer->id,
		.replyTo = std::move(replyTo),
		.date = TimeId(message.date),
		.postAuthor = postAuthor,
		// Not the same album with the messages that are still alive, otherwise
		// group actions would be applied to both. Server ids are positive.
		.groupedId = (grouped && message.groupedId)
			? (uint64(message.groupedId) ^ (uint64(1) << 63))
			: uint64(0),
	};
	const auto date = std::max(TimeId(message.date), TimeId(1));
	const auto item = media.photo.location.valid()
		? history->makeMessage(
			std::move(fields),
			CreateSavedPhoto(owner, media, date),
			text)
		: media.valid()
		? history->makeMessage(
			std::move(fields),
			CreateSavedDocument(owner, media, date),
			text)
		: history->makeMessage(
			std::move(fields),
			text,
			MTP_messageMediaEmpty());
	item->setDeleted();
	item->markDeletedAnimated();
}

} // namespace

void restoreDeletedMessages(not_null<History*> history) {
	if (!AyuSettings::getInstance().saveDeletedMessages()
		|| history->peer->isRepliesChat()) {
		return;
	}
	// The viewer is recreated on each scroll, don't query each time.
	auto &restored = history->restoredDeleted();
	const auto now = crl::now();
	if (restored.requestedAt
		&& (now - restored.requestedAt < kRestoreDeletedInterval)) {
		return;
	}
	// In the future while we're reading, so that slow disks don't restart it.
	const auto token = now + kRestoreDeletedTimeout;
	restored.requestedAt = token;

	const auto session = &history->session();
	const auto weak = base::make_weak(session);
	const auto peerId = history->peer->id;
	const auto userId = SessionUserId(session);
	const auto dialogId = getDialogIdFromPeer(history->peer);
	const auto resolve = [=]() -> History* {
		const auto strong = weak.get();
		const auto loaded = strong
			? strong->data().historyLoaded(peerId)
			: nullptr;
		return (loaded && loaded->restoredDeleted().requestedAt == token)
			? loaded
			: nullptr; // Something was removed while we were reading.
	};
	crl::async([=] {
		auto messages = ConvertToBase(AyuDatabase::getDeletedMessages(
			userId,
			dialogId,
			0,
			0,
			0,
			kRestoreDeletedLimit,
			std::string()));
		crl::on_main([=, messages = std::move(messages)]() mutable {
			const auto history = resolve();
			if (!history) {
				return;
			}
			messages.erase(
				ranges::remove_if(messages, [&](const AyuMessageBase &message) {
					return !ShouldRestore(history, message);
				}),
				end(messages));
			if (messages.empty()) {
				history->restoredDeleted().requestedAt = crl::now();
				return;
			}
			crl::async([=, messages = std::move(messages)]() mutable {
				auto photosBytesLeft = kRestorePhotosBytesLimit;
				auto list = std::vector<SavedMessage>();
				list.reserve(messages.size());
				for (auto &message : messages) {
					auto media = ReadSavedMedia(message, photosBytesLeft);
					list.push_back({ std::move(message), std::move(media) });
				}
				crl::on_main([=, list = std::move(list)] {
					const auto history = resolve();
					if (!history) {
						return;
					}
					// Oldest first, so that local ids grow with dates.
					for (const auto &saved : ranges::views::reverse(list)) {
						RestoreDeletedMessage(history, saved);
					}
					history->restoredDeleted().requestedAt = crl::now();
				});
			});
		});
	});
}

TextWithEntities deletedMessageText(
		not_null<Main::Session*> session,
		const AyuMessageBase &message) {
	auto text = MessageText(session, message);
	if (!text.empty() && !HasSavedMedia(message)) {
		return text;
	}
	const auto label = [&] {
		switch (SavedType(message.documentType)) {
		case SavedType::Photo: return "[фото]";
		case SavedType::Video: return "[видео]";
		case SavedType::Round: return "[кружок]";
		case SavedType::Voice: return "[голосовое]";
		case SavedType::Audio: return "[аудио]";
		case SavedType::Sticker: return "[стикер]";
		case SavedType::File: return "[файл]";
		case SavedType::Gif: return "[гифка]";
		default: return "[медиа]";
		}
	}();
	auto result = tr::marked(QString::fromUtf8(label));
	if (!text.empty()) {
		result.append(' ').append(std::move(text));
	}
	return result;
}

void addEditedMessage(not_null<HistoryItem*> item) {
	auto message = EditedMessage();
	Map(item, message);

	if (message.text.empty()) {
		return;
	}

	AyuDatabase::addEditedMessage(message);
}

std::vector<AyuMessageBase> getEditedMessages(
		not_null<HistoryItem*> item,
		ID minId,
		ID maxId,
		int totalLimit) {
	const auto userId = SessionUserId(&item->history()->session());
	const auto dialogId = getDialogIdFromPeer(item->history()->peer);
	const auto msgId = item->id.bare;

	return ConvertToBase(AyuDatabase::getEditedMessages(
		userId,
		dialogId,
		msgId,
		minId,
		maxId,
		totalLimit));
}

bool hasRevisions(not_null<HistoryItem*> item) {
	const auto userId = SessionUserId(&item->history()->session());
	const auto dialogId = getDialogIdFromPeer(item->history()->peer);
	const auto msgId = item->id.bare;

	return AyuDatabase::hasRevisions(userId, dialogId, msgId);
}

void removeEditedMessage(ID fakeId) {
	AyuDatabase::removeEditedMessage(fakeId);
}

void addDeletedMessage(not_null<HistoryItem*> item) {
	auto message = DeletedMessage();
	Map(item, message);

	const auto media = item->isService() ? nullptr : item->media();
	if (message.text.empty()
		&& (!media || (!media->photo() && !media->document()))) {
		return;
	}

	// The archive server could be the first to write this message.
	const auto exists = !AyuDatabase::getDeletedMessages(
		message.userId,
		message.dialogId,
		0,
		message.messageId - 1,
		message.messageId + 1,
		1).empty();
	if (exists) {
		return;
	}

	// The server also adds the file here, see ReadSavedMedia.
	AyuDatabase::addDeletedMessage(message);
}

std::vector<AyuMessageBase> getDeletedMessages(
		not_null<PeerData*> peer,
		ID topicId,
		ID minId,
		ID maxId,
		int totalLimit,
		const QString &searchQuery) {
	const auto userId = SessionUserId(&peer->session());
	return ConvertToBase(AyuDatabase::getDeletedMessages(
		userId,
		getDialogIdFromPeer(peer),
		topicId,
		minId,
		maxId,
		totalLimit,
		searchQuery.toStdString()));
}

bool hasDeletedMessages(not_null<PeerData*> peer, ID topicId) {
	const auto userId = SessionUserId(&peer->session());
	return AyuDatabase::hasDeletedMessages(userId, getDialogIdFromPeer(peer), topicId);
}

void removeDeletedMessage(not_null<HistoryItem*> item) {
	const auto &restored = item->history()->restoredDeleted().realIdByLocal;
	const auto i = restored.find(item->id);
	removeDeletedMessage(
		item->history()->peer,
		(i != end(restored)) ? i->second.bare : item->id.bare);
}

void removeDeletedMessage(not_null<PeerData*> peer, ID messageId) {
	const auto userId = SessionUserId(&peer->session());
	AyuDatabase::removeDeletedMessage(userId, getDialogIdFromPeer(peer), messageId);
	if (const auto history = peer->owner().historyLoaded(peer)) {
		history->restoredDeleted().requestedAt = 0;
	}
}

void clearDeletedMessages(not_null<PeerData*> peer, ID topicId) {
	const auto userId = SessionUserId(&peer->session());
	AyuDatabase::clearDeletedMessages(userId, getDialogIdFromPeer(peer), topicId);
	if (const auto history = peer->owner().historyLoaded(peer)) {
		history->restoredDeleted().requestedAt = 0;
	}
}

} // namespace AyuMessages

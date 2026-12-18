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
#include "data/data_forum_topic.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/text/text_utilities.h"

namespace AyuMessages {
namespace {

constexpr auto kRestoreDeletedLimit = 1000;
constexpr auto kRestoreDeletedInterval = 30 * crl::time(1000);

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

void RestoreDeletedMessage(
		not_null<History*> history,
		const AyuMessageBase &message) {
	const auto owner = &history->owner();
	const auto peer = history->peer;
	const auto realId = MsgId(message.messageId);
	auto &restored = history->restoredDeleted();
	if (message.text.empty()
		|| restored.realIds.contains(realId)
		|| owner->message(peer, realId)) {
		return;
	} else if (peer->isForum()
		&& (!message.topicId
			|| !peer->forumTopicFor(MsgId(message.topicId)))) {
		return; // Unknown topic, it would appear in General by mistake.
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

	auto text = tr::marked(QString::fromStdString(message.text));
	text.entities = Api::EntitiesFromMTP(
		&history->session(),
		AyuMapper::deserializeTextWithEntities(message.textEntities).v);

	const auto localId = owner->nextLocalMessageId();
	restored.realIds.emplace(realId);
	restored.realIdByLocal.emplace(localId, realId);
	const auto item = history->makeMessage({
		.id = localId,
		.flags = flags,
		.from = from ? from->id : peer->id,
		.replyTo = std::move(replyTo),
		.date = TimeId(message.date),
		.postAuthor = postAuthor,
	}, std::move(text), MTP_messageMediaEmpty());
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
	restored.requestedAt = now;

	const auto session = &history->session();
	const auto weak = base::make_weak(session);
	const auto peerId = history->peer->id;
	const auto userId = SessionUserId(session);
	const auto dialogId = getDialogIdFromPeer(history->peer);
	crl::async([=] {
		auto messages = ConvertToBase(AyuDatabase::getDeletedMessages(
			userId,
			dialogId,
			0,
			0,
			0,
			kRestoreDeletedLimit,
			std::string()));
		if (messages.empty()) {
			return;
		}
		crl::on_main([=, messages = std::move(messages)] {
			const auto strong = weak.get();
			const auto loaded = strong
				? strong->data().historyLoaded(peerId)
				: nullptr;
			if (!loaded || loaded->restoredDeleted().requestedAt != now) {
				return; // Something was removed while we were reading.
			}
			// Oldest first, so that local ids grow together with dates.
			for (const auto &message : ranges::views::reverse(messages)) {
				RestoreDeletedMessage(loaded, message);
			}
		});
	});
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

	if (message.text.empty()) {
		return;
	}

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

#include "ayu/data/seen_activity.h"

#include "base/flat_map.h"
#include "base/unixtime.h"
#include "settings.h"

#include <QtCore/QDateTime>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QLocale>

namespace AyuActivity {
namespace {

constexpr auto kCheckInterval = 30 * crl::time(1000);
constexpr auto kMaxFileSize = qint64(4 * 1024 * 1024);

[[nodiscard]] TimeId Find(uint64 userId) {
	static auto Map = base::flat_map<uint64, TimeId>();
	static auto Checked = crl::time(0);
	static auto Modified = QDateTime();

	const auto now = crl::now();
	if (!Checked || now - Checked > kCheckInterval) {
		Checked = now;
		const auto path = cWorkingDir() + u"tdata/activity.json"_q;
		const auto modified = QFileInfo(path).lastModified();
		auto file = QFile(path);
		if (modified != Modified
			&& file.open(QIODevice::ReadOnly)
			&& file.size() <= kMaxFileSize) {
			const auto document = QJsonDocument::fromJson(file.readAll());
			if (document.isObject()) {
				const auto object = document.object();
				Modified = modified;
				Map.clear();
				for (auto i = object.begin(); i != object.end(); ++i) {
					Map.emplace(
						i.key().toULongLong(),
						TimeId(i.value().toInt()));
				}
			}
		}
	}
	const auto i = Map.find(userId);
	return (i != end(Map)) ? i->second : TimeId(0);
}

} // namespace

QString Text(uint64 userId, TimeId now) {
	const auto when = Find(userId);
	if (when <= 0) {
		return QString();
	}
	const auto full = base::unixtime::parse(when);
	const auto today = base::unixtime::parse(now).date();
	const auto locale = QLocale();
	const auto time = locale.toString(full.time(), QLocale::ShortFormat);
	const auto day = (full.date() == today)
		? QString()
		: (full.date().addDays(1) == today)
		? QString::fromUtf8("вчера ")
		: QString(locale.toString(full.date(), QLocale::ShortFormat) + ' ');
	return QString::fromUtf8("активность ")
		+ day
		+ QString::fromUtf8("в ")
		+ time;
}

} // namespace AyuActivity

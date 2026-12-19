#include "ayu/ui/settings/settings_look.h"

#include "lang_auto.h"
#include "ayu/ui/components/message_preview.h"
#include "ayu/ui/settings/ayu_builder.h"
#include "ayu/ui/settings/settings_appearance.h"
#include "ayu/ui/settings/settings_ayu_utils.h"
#include "ayu/ayu_settings.h"
#include "data/data_cloud_themes.h"
#include "data/data_wall_paper.h"
#include "lang/lang_keys.h"
#include "settings.h"
#include "settings/sections/settings_chat.h"
#include "settings/sections/settings_main.h"
#include "settings/settings_builder.h"
#include "settings/settings_common.h"
#include "storage/localstorage.h"
#include "ui/boxes/confirm_box.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/color_editor.h"
#include "ui/wrap/padding_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/painter.h"
#include "ui/vertical_list.h"
#include "window/themes/window_theme.h"
#include "window/themes/window_theme_editor.h"
#include "window/themes/window_theme_editor_box.h"
#include "window/themes/window_theme_preview.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

#include <QtCore/QSaveFile>

namespace Settings {

using namespace Builder;
using namespace AyuBuilder;

namespace {

struct PreviewState {
	MessagePreview *widget = nullptr;
};

void BuildBubbles(SectionBuilder &builder, AyuSectionBuilder &ayu) {
	const auto controller = builder.controller();
	const auto state = std::make_shared<PreviewState>();

	builder.add([=](const WidgetContext &ctx) -> SectionBuilder::WidgetToAdd {
		auto preview = object_ptr<MessagePreview>(ctx.container, controller);
		state->widget = preview.data();
		return {
			.widget = std::move(preview),
			.margin = style::margins(
				0,
				st::defaultVerticalListSkip,
				0,
				st::settingsPrivacySkipTop),
		};
	});
	ayu.addSlider({
		.id = u"look/bubbleRadius"_q,
		.title = tr::ayu_MessageBubbleRadius(),
		.steps = 17,
		.current = AyuSettings::getInstance().messageBubbleRadius(),
		.indexToValue = [](int index) { return index; },
		.onChanged = [=](int index) {
			if (state->widget) {
				state->widget->setBubbleRadius(index);
			}
		},
		.onFinalChanged = [=](int index) {
			if (state->widget) {
				state->widget->setBubbleRadius(index);
			}
			AyuSettings::getInstance().setMessageBubbleRadius(index);
			ShowRestartPrompt(controller);
		},
		.formatLabel = [](int index) { return QString::number(index); },
	});
	ayu.addSectionDivider();
}

enum class LookColor {
	Main,
	Chat,
	Out,
	In,
	Accent,
};

// Indexed by LookColor.
using LookColors = std::array<QColor, 5>;
using PaletteColors = base::flat_map<QByteArray, QColor>;

constexpr const char *kColorTitles[] = {
	"Фон",
	"Фон переписки",
	"Мои сообщения",
	"Чужие сообщения",
	"Кнопки и ссылки",
};

struct ColorPreset {
	const char *title = nullptr;
	std::array<uint32, 5> colors;
};

constexpr ColorPreset kColorPresets[] = {
	{ "Чёрная", { 0x000000, 0x000000, 0x0f2e2a, 0x141414, 0x3fc1b0 } },
	{ "Тёмно-синяя", { 0x17212b, 0x0e1621, 0x2b5278, 0x182533, 0x2a78b8 } },
	{ "Графит", { 0x26282c, 0x1c1d20, 0x46505e, 0x303338, 0x4f74c8 } },
	{ "Светлая", { 0xffffff, 0xe3eaf0, 0xdcf3fc, 0xffffff, 0x1f78b4 } },
};

constexpr auto kTextContrast = 4.5;
constexpr auto kIconContrast = 3.;

// Relative luminance and contrast as in WCAG 2.
[[nodiscard]] double Luminance(const QColor &color) {
	const auto linear = [](int value) {
		const auto part = value / 255.;
		return (part <= 0.04045)
			? (part / 12.92)
			: std::pow((part + 0.055) / 1.055, 2.4);
	};
	return 0.2126 * linear(color.red())
		+ 0.7152 * linear(color.green())
		+ 0.0722 * linear(color.blue());
}

[[nodiscard]] double Contrast(const QColor &a, const QColor &b) {
	const auto first = Luminance(a);
	const auto second = Luminance(b);
	return (std::max(first, second) + 0.05)
		/ (std::min(first, second) + 0.05);
}

[[nodiscard]] QColor Mix(const QColor &from, const QColor &to, double part) {
	const auto mix = [&](int a, int b) {
		return int(std::lround(a + (b - a) * part));
	};
	return QColor(
		mix(from.red(), to.red()),
		mix(from.green(), to.green()),
		mix(from.blue(), to.blue()));
}

[[nodiscard]] QColor WithAlpha(QColor color, int alpha) {
	color.setAlpha(alpha);
	return color;
}

// White or black always gives at least 4.58 on any color.
[[nodiscard]] QColor TextOn(const QColor &bg) {
	for (const auto &light : { QColor(245, 245, 245), QColor(255, 255, 255) }) {
		if (Contrast(light, bg) >= kTextContrast) {
			return light;
		}
	}
	return QColor(0, 0, 0);
}

[[nodiscard]] QColor OppositeTo(const QColor &text) {
	return (text.red() > 127) ? QColor(0, 0, 0) : QColor(255, 255, 255);
}

// Hover, pressed and other variants, the same text is readable on them.
[[nodiscard]] QColor ShadeOf(const QColor &bg, double part) {
	const auto text = TextOn(bg);
	const auto result = Mix(bg, text, part);
	return (Contrast(result, text) >= kTextContrast)
		? result
		: Mix(bg, OppositeTo(text), part);
}

// Moves the color towards the limit until it's seen on all backgrounds.
[[nodiscard]] QColor Readable(
		const QColor &color,
		const QColor &limit,
		double contrast,
		const std::vector<QColor> &backgrounds) {
	constexpr auto kSteps = 20;
	for (auto i = 0; i != kSteps; ++i) {
		const auto result = Mix(color, limit, i / double(kSteps));
		const auto good = [&](const QColor &bg) {
			return Contrast(result, bg) >= contrast;
		};
		if (std::all_of(begin(backgrounds), end(backgrounds), good)) {
			return result;
		}
	}
	return limit;
}

void SetKeys(PaletteColors &to, const QByteArray &keys, const QColor &color) {
	for (const auto &key : keys.split(' ')) {
		to[key] = color;
	}
}

void FillMainColors(
		PaletteColors &to,
		const QColor &bg,
		const QColor &accent) {
	const auto text = TextOn(bg);
	const auto menu = ShadeOf(bg, 0.047);
	const auto divider = ShadeOf(bg, 0.063);
	const auto over = ShadeOf(bg, 0.086);
	const auto ripple = ShadeOf(bg, 0.13);
	const auto line = ShadeOf(bg, 0.18);
	const auto all = std::vector<QColor>{ bg, menu, divider, over, ripple };
	const auto subtext = Readable(Mix(bg, text, 0.5), text, kIconContrast, all);
	const auto link = Readable(accent, text, kTextContrast, all);
	const auto mark = Readable(accent, text, kIconContrast, all);
	const auto error = Readable(QColor(216, 77, 77), text, kTextContrast, all);
	const auto good = Readable(QColor(74, 180, 74), text, kTextContrast, all);

	SetKeys(
		to,
		"windowBg boxBg boxSearchBg contactsBg lightButtonBg emojiPanBg "
		"emojiPanCategories emojiPanHeaderBg mainMenuBg notificationBg "
		"introBg mediaPlayerBg mediaviewFileBg dialogsBg sideBarBg topBarBg "
		"titleBg titleBgActive titleButtonBg titleButtonBgActive "
		"titleButtonCloseBg titleButtonCloseBgActive historyPinnedBg "
		"historyComposeAreaBg historyReplyBg historyComposeButtonBg",
		bg);
	SetKeys(to, "menuBg", menu);
	SetKeys(to, "boxDividerBg searchedBarBg historyUnreadBarBg", divider);
	SetKeys(
		to,
		"windowBgOver contactsBgOver lightButtonBgOver attentionButtonBgOver "
		"filterInputActiveBg filterInputInactiveBg botKbBg dialogsBgOver "
		"sideBarBgActive historyComposeButtonBgOver historyToDownBg "
		"titleButtonBgOver titleButtonBgActiveOver tooltipBg",
		over);
	SetKeys(
		to,
		"windowBgRipple menuBgOver menuBgRipple lightButtonBgRipple "
		"attentionButtonBgRipple botKbDownBg dialogsRippleBg "
		"sideBarBgRipple historyComposeButtonBgRipple historyToDownBgOver "
		"historyToDownBgRipple",
		ripple);
	SetKeys(
		to,
		"menuSeparatorFg tooltipBorderFg sliderBgInactive "
		"mediaPlayerInactiveFg",
		line);
	SetKeys(to, "menuFgDisabled inputBorderFg", Mix(bg, text, 0.4));
	SetKeys(to, "shadowFg historyUnreadBarBorder", WithAlpha(text, 0x16));
	SetKeys(to, "scrollBarBg", WithAlpha(text, 0x53));
	SetKeys(to, "scrollBarBgOver", WithAlpha(text, 0x7a));
	SetKeys(to, "scrollBg", WithAlpha(text, 0x1a));
	SetKeys(to, "scrollBgOver", WithAlpha(text, 0x2c));
	SetKeys(
		to,
		"windowFg windowFgOver windowBoldFg windowBoldFgOver boxTextFg "
		"boxTitleFg contactsNameFg introTitleFg botKbColor tooltipFg "
		"mediaviewFileNameFg titleFgActive historyComposeAreaFg "
		"notificationsBoxMonitorFg dialogsNameFg dialogsNameFgOver "
		"dialogsChatIconFg dialogsChatIconFgOver dialogsArchiveFg "
		"dialogsArchiveFgOver menuIconFgOver dialogsMenuIconFgOver "
		"cancelIconFgOver boxTitleCloseFgOver smallCloseIconFgOver "
		"historyReplyCancelFgOver historyComposeIconFgOver "
		"historyToDownFgOver titleButtonFgOver titleButtonFgActiveOver",
		text);
	SetKeys(
		to,
		"windowSubTextFg windowSubTextFgOver placeholderFg "
		"placeholderFgActive contactsStatusFg contactsStatusFgOver "
		"membersAboutLimitFg boxTitleAdditionalFg searchedBarFg "
		"emojiPanHeaderFg introDescriptionFg mediaviewFileSizeFg "
		"profileStatusFgOver titleFg titleButtonFg titleButtonFgActive "
		"titleButtonCloseFg titleButtonCloseFgActive dialogsDateFg "
		"dialogsDateFgOver dialogsTextFg dialogsTextFgOver "
		"dialogsSendingIconFg dialogsSendingIconFgOver menuIconFg "
		"menuSubmenuArrowFg dialogsMenuIconFg cancelIconFg "
		"smallCloseIconFg boxTitleCloseFg checkboxFg emojiIconFg "
		"emojiSubIconFgActive historyReplyCancelFg historyComposeIconFg "
		"historyComposeAreaFgService historyToDownFg sideBarTextFg "
		"sideBarIconFg",
		subtext);
	SetKeys(
		to,
		"windowActiveTextFg lightButtonFg lightButtonFgOver "
		"contactsStatusFgOnline dialogsTextFgService "
		"dialogsTextFgServiceOver historyUnreadBarFg sideBarTextFgActive "
		"sideBarIconFgActive currencyFg",
		link);
	SetKeys(
		to,
		"activeLineFg filterInputBorderFg sliderBgActive mediaPlayerActiveFg "
		"dialogsSentIconFg dialogsSentIconFgOver dialogsOnlineBadgeFg "
		"dialogsMentionIconFg profileVerifiedCheckBg profileAdminStartFg "
		"notificationSampleUserpicFg historySendIconFg historySendIconFgOver "
		"historyReplyIconFg",
		mark);
	SetKeys(
		to,
		"boxTextFgError attentionButtonFg attentionButtonFgOver "
		"activeLineFgError callArrowMissedFg dialogsDraftFg "
		"dialogsDraftFgOver dialogsScamFg dialogsScamFgOver",
		error);
	SetKeys(to, "boxTextFgGood secretChatFg callArrowFg", good);

	const auto onAccent = TextOn(accent);
	const auto accentOver = ShadeOf(accent, 0.1);
	const auto accentRipple = ShadeOf(accent, 0.2);
	SetKeys(
		to,
		"windowBgActive activeButtonBg overviewCheckBgActive dialogsUnreadBg "
		"dialogsUnreadBgOver dialogsVerifiedIconBg dialogsVerifiedIconBgOver "
		"dialogsBgActive dialogsUnreadFgActive dialogsVerifiedIconFgActive "
		"sideBarBadgeBg sideBarBadgeBgActive sideBarBadgeBgMutedActive "
		"mainMenuCoverBg notificationsBoxScreenBg callBarBg",
		accent);
	SetKeys(to, "activeButtonBgOver mainMenuCloudBg", accentOver);
	SetKeys(
		to,
		"activeButtonBgRipple dialogsRippleBgActive callBarMuteRipple",
		accentRipple);
	SetKeys(
		to,
		"windowFgActive activeButtonFg activeButtonFgOver "
		"activeButtonSecondaryFg activeButtonSecondaryFgOver "
		"overviewCheckFgActive profileVerifiedCheckFg mainMenuCloudFg "
		"callBarFg sideBarBadgeFg dialogsUnreadFg dialogsUnreadFgOver "
		"dialogsVerifiedIconFg dialogsVerifiedIconFgOver "
		"dialogsNameFgActive dialogsChatIconFgActive dialogsDateFgActive "
		"dialogsTextFgActive dialogsTextFgServiceActive dialogsDraftFgActive "
		"dialogsSendingIconFgActive dialogsSentIconFgActive "
		"dialogsVerifiedIconBgActive dialogsUnreadBgActive "
		"dialogsUnreadBgMutedActive dialogsOnlineBadgeFgActive "
		"dialogsScamFgActive",
		onAccent);

	// Muted counters have the same text color as the usual ones.
	SetKeys(
		to,
		"dialogsUnreadBgMuted dialogsUnreadBgMutedOver sideBarBadgeBgMuted "
		"callBarBgMuted",
		Readable(subtext, OppositeTo(onAccent), kTextContrast, { onAccent }));
}

// In the keys '$' is for In / Out and '#' is for the selected state.
void FillBubbleColors(
		PaletteColors &to,
		bool out,
		const QColor &color,
		const QColor &accent) {
	for (const auto selected : { false, true }) {
		const auto bg = selected ? Mix(color, accent, 0.25) : color;
		const auto text = TextOn(bg);
		const auto set = [&](QByteArray keys, const QColor &value) {
			keys.replace("$", out ? "Out" : "In");
			keys.replace("#", selected ? "Selected" : "");
			SetKeys(to, keys, value);
		};
		const auto readable = [&](const QColor &value, double contrast) {
			return Readable(value, text, contrast, { bg });
		};
		const auto mark = readable(accent, kIconContrast);
		const auto good = readable(QColor(74, 180, 74), kIconContrast);
		const auto error = readable(QColor(216, 77, 77), kIconContrast);

		set("msg$Bg# historyFile$IconFg# historyFile$RadialFg#", bg);
		set("historyText$Fg# historyFileName$Fg#", text);
		set(
			"msg$DateFg# media$Fg#",
			readable(Mix(bg, text, 0.5), kIconContrast));
		set(
			"historyLink$Fg# msg$ServiceFg# msgFileThumbLink$Fg# msg$MonoFg#",
			readable(accent, kTextContrast));
		set("msgFile$Bg# msgWaveform$Active#", mark);
		set(
			selected ? "msg$ReplyBarSelColor" : "msg$ReplyBarColor",
			mark);
		set("msgWaveform$Inactive#", Mix(bg, text, 0.35));
		set("historyCallArrow$Fg#", good);
		if (out) {
			set("historyOutIconFg#", mark);
			if (!selected) {
				set("historySendingOutIconFg", mark);
			}
			continue;
		}
		set("historyCallArrowMissedInFg#", error);
		if (!selected) {
			set("msgFileInBgOver", readable(Mix(mark, text, 0.1), kIconContrast));
			set("historySendingInIconFg", mark);
			set("rankAdminFg", readable(QColor(73, 163, 85), kTextContrast));
			set("rankOwnerFg", readable(QColor(149, 106, 200), kTextContrast));
			set("rankUserFg", readable(Mix(bg, text, 0.5), kIconContrast));
		}
		constexpr uint32 kNames[] = {
			0xc03d33,
			0x4fad2d,
			0xd09306,
			0x168acd,
			0x8544d6,
			0xcd4073,
			0x2996ad,
			0xce671b,
		};
		for (auto i = 0; i != int(std::size(kNames)); ++i) {
			set(
				"historyPeer" + QByteArray::number(i + 1) + "NameFg#",
				readable(QColor(QRgb(kNames[i])), kTextContrast));
		}
	}
}

// Never a real file, so the theme file chosen by the user stays untouched.
[[nodiscard]] QString EditedThemePath() {
	return u"special://edited-colors"_q;
}

// The look before the first edit, separate for the day and night themes.
[[nodiscard]] QString ColorsBeforePath() {
	return cWorkingDir() + (Window::Theme::IsNightMode()
		? u"tdata/colors-before-night"_q
		: u"tdata/colors-before-day"_q);
}

// An earlier version opened the full editor from here, it saves local
// themes with an empty document id.
[[nodiscard]] bool ColorsEdited() {
	const auto &object = Window::Theme::Background()->themeObject();
	return (object.pathAbsolute == EditedThemePath()
			|| object.pathAbsolute == Window::Theme::CachedThemePath(0))
		&& QFile::exists(ColorsBeforePath());
}

// All the colors as they are now, with the changed ones replaced.
[[nodiscard]] QByteArray CurrentPalette(
		const PaletteColors &changed) {
	auto result = QByteArray();
	for (const auto &row : style::main_palette::data()) {
		const auto name = QByteArray(row.name.data(), int(row.name.size()));
		const auto i = changed.find(name);
		const auto color = (i != end(changed))
			? i->second
			: style::main_palette::get()->colorAtIndex(
				style::internal::GetPaletteIndex(row.name))->c;
		result.append(name);
		result.append(": ");
		result.append(Window::Theme::ColorHexString(color));
		result.append(";\n");
	}
	return result;
}

[[nodiscard]] QColor ChatBackgroundColor() {
	const auto background = Window::Theme::Background();
	if (const auto fill = background->colorForFill()) {
		return *fill;
	}
	const auto &colors = background->paper().backgroundColors();
	const auto &image = background->prepared();
	return !colors.empty()
		? colors.front()
		: !image.isNull()
		? image.pixelColor(image.rect().center())
		: st::windowBg->c;
}

[[nodiscard]] LookColors CurrentColors() {
	return {
		st::windowBg->c,
		ChatBackgroundColor(),
		st::msgOutBg->c,
		st::msgInBg->c,
		st::windowBgActive->c,
	};
}

[[nodiscard]] bool WriteBytes(const QString &path, const QByteArray &bytes) {
	auto file = QSaveFile(path);
	return !bytes.isEmpty()
		&& file.open(QIODevice::WriteOnly)
		&& (file.write(bytes) == bytes.size())
		&& file.commit();
}

// The image is empty if the wallpaper doesn't need it.
[[nodiscard]] std::pair<Data::WallPaper, QImage> CurrentWallPaper() {
	const auto background = Window::Theme::Background();
	const auto &paper = background->paper();
	if (Data::IsThemeWallPaper(paper) || Data::IsDefaultWallPaper(paper)) {
		return { paper, QImage() };
	} else if (paper.isPattern()) {
		// The pattern itself is not available, only the resulting image.
		return {
			Data::WallPaper(paper.id()),
			background->createCurrentImage(),
		};
	} else if (!paper.backgroundColors().empty()) {
		return { paper, QImage() };
	}
	// The prepared image is already blurred.
	return { paper.withBlurred(false), background->prepared() };
}

// The theme and the wallpaper as they were before the first edit.
[[nodiscard]] bool SaveColorsBefore() {
	using namespace Window::Theme;

	const auto object = Local::ReadThemeContent();
	const auto [paper, image] = CurrentWallPaper();
	auto bytes = QByteArray();
	{
		auto stream = QDataStream(&bytes, QIODevice::WriteOnly);
		stream.setVersion(QDataStream::Qt_5_1);
		stream
			<< object.pathAbsolute
			<< object.content
			<< paper.serialize()
			<< image
			<< Background()->tile();
	}
	return WriteBytes(ColorsBeforePath(), bytes);
}

// Local only, nothing is uploaded to the cloud themes.
bool ApplyPreview(
		std::unique_ptr<Window::Theme::Preview> preview,
		const QString &path) {
	if (!preview) {
		return false;
	}
	preview->object.pathAbsolute = path;
	preview->object.pathRelative = path;
	if (preview->instance.background.isNull()) {
		preview->instance.tiled = Window::Theme::Background()->tile();
	}
	Window::Theme::Apply(std::move(preview));
	Window::Theme::KeepApplied();
	return true;
}

// All the colors are applied if the changed one is not specified.
bool ApplyColors(
		const LookColors &colors,
		std::optional<LookColor> only = std::nullopt) {
	using namespace Window::Theme;

	if (!ColorsEdited() && !SaveColorsBefore()) {
		return false;
	}
	const auto changes = [&](LookColor color) {
		return !only || (*only == color);
	};
	const auto get = [&](LookColor color) {
		return colors[int(color)];
	};
	const auto accent = get(LookColor::Accent);
	const auto accentChanges = changes(LookColor::Accent);
	auto changed = PaletteColors();
	if (accentChanges || changes(LookColor::Main)) {
		FillMainColors(changed, get(LookColor::Main), accent);
	}
	if (accentChanges || changes(LookColor::Out)) {
		FillBubbleColors(changed, true, get(LookColor::Out), accent);
	}
	if (accentChanges || changes(LookColor::In)) {
		FillBubbleColors(changed, false, get(LookColor::In), accent);
	}
	// Custom wallpapers are stored separately and they stay as they are.
	const auto palette = CurrentPalette(changed);
	const auto content = Data::IsThemeWallPaper(Background()->paper())
		? CollectForExport(palette)
		: palette;
	if (!ApplyPreview(
			PreviewFromFile(content, QString(), Data::CloudTheme()),
			EditedThemePath())) {
		return false;
	}
	if (changes(LookColor::Chat)) {
		const auto chat = get(LookColor::Chat);
		const auto slug = chat.name(QColor::HexRgb).mid(1);
		if (const auto paper = Data::WallPaper::FromColorsSlug(slug)) {
			Background()->set(*paper);
		}
	}
	return true;
}

bool RestoreColors() {
	using namespace Window::Theme;

	auto path = QString();
	auto content = QByteArray();
	auto serialized = QByteArray();
	auto image = QImage();
	auto tile = false;
	{
		auto file = QFile(ColorsBeforePath());
		if (!file.open(QIODevice::ReadOnly)) {
			return false;
		}
		auto stream = QDataStream(&file);
		stream.setVersion(QDataStream::Qt_5_1);
		stream >> path >> content >> serialized >> image >> tile;
		if (stream.status() != QDataStream::Ok) {
			return false;
		}
	}
	const auto was = Data::WallPaper::FromSerialized(serialized);
	if (!was) {
		return false;
	}
	const auto background = Background();

	// The full editor packs any wallpaper into the theme, colors chosen
	// here are custom ones. Everything else was chosen separately, keep it.
	const auto &now = background->paper();
	const auto edited = Data::IsThemeWallPaper(now)
		|| (Data::IsCustomWallPaper(now)
			&& !now.isPattern()
			&& (now.backgroundColors().size() == 1));
	auto target = edited
		? std::make_pair(*was, std::move(image))
		: CurrentWallPaper();
	const auto fromTheme = Data::IsThemeWallPaper(target.first);

	if (path.isEmpty() && IsNightMode()) {
		path = NightThemePath();
	}
	const auto isDefault = path.isEmpty();
	if (isDefault) {
		ApplyDefaultWithPath(path);
		KeepApplied();
	} else {
		const auto embedded = IsEmbeddedTheme(path);
		auto preview = PreviewFromFile(
			embedded ? QByteArray() : content,
			embedded ? path : QString(),
			Data::CloudTheme());
		if (preview && !fromTheme) {
			// The separate wallpaper stays with the restored theme.
			preview->instance.background = QImage();
		}
		if (!ApplyPreview(std::move(preview), path)) {
			return false;
		}
	}
	if ((edited || isDefault)
		&& (!fromTheme || !Data::IsThemeWallPaper(background->paper()))) {
		background->set(target.first, std::move(target.second));
	}
	if (edited) {
		background->setTile(tile);
	}
	QFile::remove(ColorsBeforePath());
	return true;
}

[[nodiscard]] bool CheckNotEditing(
		not_null<Window::SessionController*> controller) {
	if (!Window::Theme::Background()->editingTheme()) {
		return true;
	}
	controller->show(Ui::MakeInformBox(
		tr::lng_theme_editor_cant_change_theme()));
	return false;
}

void ShowThemeError(not_null<Window::SessionController*> controller) {
	controller->show(Ui::MakeInformBox(tr::lng_theme_editor_error()));
}

void EditColor(
		not_null<Window::SessionController*> controller,
		LookColor which) {
	if (!CheckNotEditing(controller)) {
		return;
	}
	const auto night = Window::Theme::IsNightMode();
	const auto path = Window::Theme::Background()->themeObject().pathAbsolute;
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		const auto editor = box->addRow(object_ptr<ColorEditor>(
			box,
			ColorEditor::Mode::RGBA,
			CurrentColors()[int(which)]));
		const auto save = crl::guard(controller, [=] {
			const auto background = Window::Theme::Background();
			if (background->editingTheme()
				|| (Window::Theme::IsNightMode() != night)
				|| (background->themeObject().pathAbsolute != path)) {
				box->closeBox();
				controller->showToast(QString::fromUtf8(
					"Тема сменилась, выберите цвет ещё раз"));
				return;
			}
			// Semi-transparent backgrounds are not repainted correctly.
			auto color = editor->color();
			color.setAlpha(255);
			auto colors = CurrentColors();
			colors[int(which)] = color;
			const auto applied = ApplyColors(colors, which);
			box->closeBox();
			if (!applied) {
				ShowThemeError(controller);
			}
		});
		editor->submitRequests(
		) | rpl::on_next(save, editor->lifetime());

		box->setFocusCallback([=] {
			editor->setInnerFocus();
		});
		box->addButton(tr::lng_settings_save(), save);
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
		box->setTitle(rpl::single(
			QString::fromUtf8(kColorTitles[int(which)])));
		box->setWidth(editor->width());
	}));
}

void AddColorRow(
		not_null<Window::SessionController*> controller,
		not_null<Ui::VerticalLayout*> container,
		LookColor which) {
	const auto button = AddButtonWithIcon(
		container,
		rpl::single(QString::fromUtf8(kColorTitles[int(which)])),
		st::settingsButtonNoIcon);
	button->setClickedCallback([=] {
		EditColor(controller, which);
	});

	const auto size = st::settingsAccentColorSize;
	const auto sample = Ui::CreateChild<Ui::RpWidget>(button.get());
	sample->setAttribute(Qt::WA_TransparentForMouseEvents);
	sample->resize(size, size);
	button->sizeValue(
	) | rpl::on_next([=](QSize outer) {
		sample->moveToRight(
			st::settingsButtonRightSkip,
			(outer.height() - size) / 2,
			outer.width());
	}, sample->lifetime());
	sample->paintRequest(
	) | rpl::on_next([=] {
		auto p = QPainter(sample);
		auto hq = PainterHighQualityEnabler(p);
		// The outline is for colors equal to the background.
		p.setPen(st::windowSubTextFg);
		p.setBrush(CurrentColors()[int(which)]);
		p.drawEllipse(QRectF(sample->rect()).adjusted(0.5, 0.5, -0.5, -0.5));
	}, sample->lifetime());
	Window::Theme::Background()->updates(
	) | rpl::on_next([=] {
		sample->update();
	}, sample->lifetime());
	sample->show();
}

// Each button is painted with the colors of its preset, two in a line.
void AddColorPresets(
		not_null<Window::SessionController*> controller,
		not_null<Ui::VerticalLayout*> container) {
	constexpr auto kColumns = 2;
	constexpr auto kCount = int(std::size(kColorPresets));
	const auto skip = st::defaultVerticalListSkip;
	const auto height = st::defaultActiveButton.height;
	const auto rows = (kCount + kColumns - 1) / kColumns;
	const auto grid = container->add(
		object_ptr<Ui::FixedHeightWidget>(
			container,
			rows * (height + skip)),
		st::boxRowPadding);
	for (auto i = 0; i != kCount; ++i) {
		const auto title = QString::fromUtf8(kColorPresets[i].title);
		auto colors = LookColors();
		for (auto j = 0; j != int(colors.size()); ++j) {
			colors[j] = QColor(QRgb(kColorPresets[i].colors[j]));
		}
		const auto button = Ui::CreateChild<Ui::AbstractButton>(grid);
		button->setAccessibleName(title);
		button->setClickedCallback([=] {
			if (CheckNotEditing(controller) && !ApplyColors(colors)) {
				ShowThemeError(controller);
			}
		});
		grid->widthValue(
		) | rpl::on_next([=](int width) {
			const auto single = (width - (kColumns - 1) * skip) / kColumns;
			button->setGeometry(
				(i % kColumns) * (single + skip),
				(i / kColumns) * (height + skip),
				single,
				height);
		}, button->lifetime());
		button->paintRequest(
		) | rpl::on_next([=] {
			auto p = QPainter(button);
			auto hq = PainterHighQualityEnabler(p);
			const auto bg = colors[int(LookColor::Main)];
			const auto radius = st::roundRadiusLarge;
			const auto dot = height / 3;
			p.setPen(st::windowSubTextFg);
			p.setBrush(bg);
			p.drawRoundedRect(
				QRectF(button->rect()).adjusted(0.5, 0.5, -0.5, -0.5),
				radius,
				radius);
			p.setPen(Qt::NoPen);
			p.setBrush(colors[int(LookColor::Accent)]);
			p.drawEllipse(dot, dot, dot, dot);
			p.setPen(TextOn(bg));
			p.setFont(st::semiboldFont);
			p.drawText(
				button->rect().marginsRemoved({ 3 * dot, 0, 0, 0 }),
				title,
				QTextOption(Qt::AlignLeft | Qt::AlignVCenter));
		}, button->lifetime());
		button->show();
	}
}

void BuildColors(SectionBuilder &builder) {
	builder.add([](const WidgetContext &ctx) {
		const auto container = ctx.container;
		const auto controller = ctx.controller;

		Ui::AddSkip(container);
		Ui::AddSubsectionTitle(
			container,
			rpl::single(QString::fromUtf8("Цвета")));
		AddColorPresets(controller, container);
		for (auto i = 0; i != int(std::size(kColorTitles)); ++i) {
			AddColorRow(controller, container, LookColor(i));
		}
		AddButtonWithIcon(
			container,
			rpl::single(QString::fromUtf8("Вернуть как было")),
			st::settingsButton,
			{ &st::menuIconRestore }
		)->setClickedCallback([=] {
			if (!CheckNotEditing(controller)) {
				return;
			} else if (!ColorsEdited()) {
				controller->showToast(
					QString::fromUtf8("Цвета здесь ещё не менялись"));
			} else if (!RestoreColors()) {
				ShowThemeError(controller);
			}
		});
		Ui::AddSkip(container);
		Ui::AddDivider(container);
		return SectionBuilder::WidgetToAdd{};
	});
}

void BuildThemes(SectionBuilder &builder) {
	builder.add([](const WidgetContext &ctx) {
		const auto container = ctx.container.get();
		SetupThemeOptions(ctx.controller, container, ctx.highlights);
		SetupThemeSettings(ctx.controller, container, ctx.highlights);
		SetupChatBackground(ctx.controller, container, ctx.highlights);
		if (HasInterfaceScale()) {
			Ui::AddDivider(container);
			Ui::AddSkip(container);
			SetupInterfaceScale(&ctx.controller->window(), container);
			Ui::AddSkip(container);
		}
		SetupCloudThemes(ctx.controller, container, ctx.highlights);
		return SectionBuilder::WidgetToAdd{};
	});
}

const auto kMeta = BuildHelper({
	.id = AyuLook::Id(),
	.parentId = MainId(),
	.title = &tr::ayu_CategoryAppearance,
	.icon = &st::menuIconPalette,
}, [](SectionBuilder &builder) {
	auto ayu = AyuSectionBuilder(builder);

	builder.addSkip();
	BuildBubbles(builder, ayu);
	BuildColors(builder);
	BuildThemes(builder);
	builder.addDivider();
	builder.addSkip();
	builder.addSectionButton({
		.title = rpl::single(QString::fromUtf8("Аватары, значок и меню")),
		.targetSection = AyuAppearanceId(),
		.icon = { &st::menuIconProfile },
	});
	builder.addSkip();
});

} // namespace

rpl::producer<QString> AyuLook::title() {
	return tr::ayu_CategoryAppearance();
}

AyuLook::AyuLook(
		QWidget *parent,
		not_null<Window::SessionController*> controller)
: Section(parent, controller) {
	setupContent();
}

void AyuLook::setupContent() {
	const auto content = Ui::CreateChild<Ui::VerticalLayout>(this);
	build(content, kMeta.build);
	Ui::ResizeFitChild(this, content);
}

} // namespace Settings

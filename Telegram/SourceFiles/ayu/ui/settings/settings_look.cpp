#include "ayu/ui/settings/settings_look.h"

#include "lang_auto.h"
#include "ayu/ui/components/message_preview.h"
#include "ayu/ui/settings/ayu_builder.h"
#include "ayu/ui/settings/settings_appearance.h"
#include "ayu/ui/settings/settings_ayu_utils.h"
#include "ayu/ayu_settings.h"
#include "core/file_utilities.h"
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

// Palette keys are separated by spaces, the first one is shown in the row.
// Shades are hover / pressed variants, they are counted from the color.
struct ColorRow {
	const char *title = nullptr;
	const char *keys = nullptr;
	const char *shades = nullptr;
};

constexpr ColorRow kColorRows[] = {
	{
		"Фон приложения",
		"windowBg boxBg boxSearchBg menuBg contactsBg lightButtonBg "
		"emojiPanBg emojiPanCategories emojiPanHeaderBg mainMenuBg "
		"notificationBg introBg mediaPlayerBg mediaviewFileBg "
		"filterInputActiveBg historyToDownBg overviewCheckBorder "
		"titleBg titleBgActive titleButtonBg titleButtonBgActive "
		"titleButtonCloseBg titleButtonCloseBgActive",
		"windowBgOver windowBgRipple menuBgOver menuBgRipple "
		"contactsBgOver lightButtonBgOver lightButtonBgRipple "
		"filterInputInactiveBg boxDividerBg searchedBarBg "
		"botKbBg botKbDownBg historyToDownBgOver historyToDownBgRipple "
		"titleButtonBgOver titleButtonBgActiveOver",
	},
	{ "Фон чата", "", "" },
	{
		"Список чатов",
		"dialogsBg",
		"dialogsBgOver dialogsRippleBg",
	},
	{
		"Выделенный чат",
		"dialogsBgActive dialogsVerifiedIconFgActive dialogsUnreadFgActive",
		"dialogsRippleBgActive",
	},
	{
		"Папки слева",
		"sideBarBg",
		"sideBarBgActive sideBarBgRipple",
	},
	{
		"Верхняя панель чата",
		"topBarBg historyPinnedBg",
		"",
	},
	{
		"Мои сообщения",
		"msgOutBg historyFileOutIconFg historyFileOutRadialFg",
		"",
	},
	{
		"Чужие сообщения",
		"msgInBg historyFileInIconFg historyFileInRadialFg",
		"",
	},
	{
		"Поле ввода",
		"historyComposeAreaBg historyReplyBg historyComposeButtonBg",
		"historyComposeButtonBgOver historyComposeButtonBgRipple",
	},
	{
		"Текст",
		"windowFg windowFgOver windowBoldFg windowBoldFgOver "
		"boxTextFg boxTitleFg contactsNameFg introTitleFg botKbColor "
		"mediaviewFileNameFg titleFgActive historyComposeAreaFg "
		"dialogsNameFg dialogsNameFgOver "
		"dialogsChatIconFg dialogsChatIconFgOver "
		"dialogsArchiveFg dialogsArchiveFgOver "
		"historyTextInFg historyTextInFgSelected "
		"historyTextOutFg historyTextOutFgSelected "
		"historyFileNameInFg historyFileNameInFgSelected "
		"historyFileNameOutFg historyFileNameOutFgSelected",
		"",
	},
	{
		"Второстепенный текст и значки",
		"windowSubTextFg windowSubTextFgOver "
		"placeholderFg placeholderFgActive "
		"contactsStatusFg contactsStatusFgOver membersAboutLimitFg "
		"boxTitleAdditionalFg searchedBarFg emojiPanHeaderFg "
		"introDescriptionFg mediaviewFileSizeFg titleFg "
		"dialogsDateFg dialogsDateFgOver dialogsTextFg dialogsTextFgOver "
		"menuIconFg menuIconFgOver dialogsMenuIconFg dialogsMenuIconFgOver "
		"cancelIconFg cancelIconFgOver boxTitleCloseFg boxTitleCloseFgOver "
		"historyReplyCancelFg historyReplyCancelFgOver "
		"historyComposeIconFg historyComposeIconFgOver "
		"historyToDownFg historyToDownFgOver emojiIconFg",
		"",
	},
	{
		"Время и пометки",
		"msgInDateFg msgInDateFgSelected msgOutDateFg msgOutDateFgSelected "
		"mediaInFg mediaInFgSelected mediaOutFg mediaOutFgSelected "
		"historyComposeAreaFgService",
		"",
	},
	{
		"Кнопки и счётчики",
		"windowBgActive activeButtonBg activeLineFg filterInputBorderFg "
		"sliderBgActive mediaPlayerActiveFg overviewCheckBgActive "
		"dialogsUnreadBg dialogsUnreadBgOver "
		"dialogsVerifiedIconBg dialogsVerifiedIconBgOver "
		"dialogsMentionIconFg profileVerifiedCheckBg profileAdminStartFg "
		"msgFileInBg msgWaveformInActive "
		"msgInReplyBarColor msgInReplyBarSelColor "
		"historySendIconFg historySendIconFgOver historyReplyIconFg "
		"sideBarBadgeBg sideBarBadgeBgActive sideBarBadgeBgMutedActive "
		"sideBarTextFgActive sideBarIconFgActive",
		"activeButtonBgOver activeButtonBgRipple msgFileInBgOver",
	},
	{
		"Ссылки",
		"windowActiveTextFg lightButtonFg lightButtonFgOver "
		"contactsStatusFgOnline dialogsTextFgService "
		"dialogsTextFgServiceOver historyLinkInFg historyLinkInFgSelected "
		"historyLinkOutFg historyLinkOutFgSelected "
		"msgInServiceFg msgInServiceFgSelected "
		"msgOutServiceFg msgOutServiceFgSelected "
		"msgFileThumbLinkInFg msgFileThumbLinkInFgSelected "
		"msgFileThumbLinkOutFg msgFileThumbLinkOutFgSelected",
		"",
	},
};

// The chat background is a wallpaper, it has no palette keys.
[[nodiscard]] bool IsChatBackground(const ColorRow &row) {
	return !*row.keys;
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

// The full editor saves local themes with an empty document id.
[[nodiscard]] bool ColorsEdited() {
	const auto &object = Window::Theme::Background()->themeObject();
	return (object.pathAbsolute == EditedThemePath()
			|| object.pathAbsolute == Window::Theme::CachedThemePath(0))
		&& QFile::exists(ColorsBeforePath());
}

// All the colors as they are now, with the changed ones replaced.
[[nodiscard]] QByteArray CurrentPalette(
		const base::flat_map<QByteArray, QColor> &changed) {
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

[[nodiscard]] QColor RowColor(const ColorRow &row) {
	if (IsChatBackground(row)) {
		return ChatBackgroundColor();
	}
	const auto name = QByteArray(row.keys).split(' ').front();
	return style::main_palette::get()->colorAtIndex(
		style::internal::GetPaletteIndex(
			QLatin1String(name.constData(), name.size())))->c;
}

[[nodiscard]] QColor ShadeOf(const QColor &color) {
	const auto hsl = color.toHsl();
	const auto lightness = hsl.lightness();
	return QColor::fromHsl(
		hsl.hslHue(),
		hsl.hslSaturation(),
		lightness + (lightness < 128 ? 20 : -20)).toRgb();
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

bool ApplyRowColor(const ColorRow &row, const QColor &color) {
	using namespace Window::Theme;

	if (!ColorsEdited() && !SaveColorsBefore()) {
		return false;
	}
	auto changed = base::flat_map<QByteArray, QColor>();
	if (!IsChatBackground(row)) {
		for (const auto &key : QByteArray(row.keys).split(' ')) {
			changed[key] = color;
		}
		const auto shade = ShadeOf(color);
		for (const auto &key : QByteArray(row.shades).split(' ')) {
			changed[key] = shade;
		}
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
	if (IsChatBackground(row)) {
		const auto slug = color.name(QColor::HexRgb).mid(1);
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

void EditRowColor(
		not_null<Window::SessionController*> controller,
		const ColorRow &row) {
	if (!CheckNotEditing(controller)) {
		return;
	}
	const auto night = Window::Theme::IsNightMode();
	const auto path = Window::Theme::Background()->themeObject().pathAbsolute;
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		const auto editor = box->addRow(object_ptr<ColorEditor>(
			box,
			ColorEditor::Mode::RGBA,
			RowColor(row)));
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
			const auto applied = ApplyRowColor(row, color);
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
		box->setTitle(rpl::single(QString::fromUtf8(row.title)));
		box->setWidth(editor->width());
	}));
}

void AddColorRow(
		not_null<Window::SessionController*> controller,
		not_null<Ui::VerticalLayout*> container,
		const ColorRow &row) {
	const auto button = AddButtonWithIcon(
		container,
		rpl::single(QString::fromUtf8(row.title)),
		st::settingsButtonNoIcon);
	button->setClickedCallback([=] {
		EditRowColor(controller, row);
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
		p.setBrush(RowColor(row));
		p.drawEllipse(QRectF(sample->rect()).adjusted(0.5, 0.5, -0.5, -0.5));
	}, sample->lifetime());
	Window::Theme::Background()->updates(
	) | rpl::on_next([=] {
		sample->update();
	}, sample->lifetime());
	sample->show();
}

void SaveColorsToFile(not_null<Window::SessionController*> controller) {
	// No parent, the settings could be closed while choosing the file.
	FileDialog::GetWritePath(
		QPointer<QWidget>(),
		tr::lng_theme_editor_choose_name(tr::now),
		u"Themes (*.tdesktop-theme)"_q,
		u"my-colors.tdesktop-theme"_q,
		crl::guard(controller, [=](const QString &path) {
			if (WriteBytes(
					path,
					Window::Theme::CollectForExport(CurrentPalette({})))) {
				controller->showToast(tr::lng_theme_editor_done(tr::now));
			} else {
				ShowThemeError(controller);
			}
		}));
}

void BuildColors(SectionBuilder &builder) {
	builder.add([](const WidgetContext &ctx) {
		const auto container = ctx.container;
		const auto controller = ctx.controller;

		Ui::AddSkip(container);
		Ui::AddSubsectionTitle(
			container,
			rpl::single(QString::fromUtf8("Цвета")));
		for (const auto &row : kColorRows) {
			AddColorRow(controller, container, row);
		}
		AddButtonWithIcon(
			container,
			rpl::single(QString::fromUtf8("Все цвета")),
			st::settingsButton,
			{ &st::menuIconPalette }
		)->setClickedCallback([=] {
			if (!CheckNotEditing(controller)) {
				return;
			} else if (!ColorsEdited() && !SaveColorsBefore()) {
				ShowThemeError(controller);
				return;
			}
			Window::Theme::StartEditor(
				&controller->window(),
				Data::CloudTheme());
		});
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
		AddButtonWithIcon(
			container,
			rpl::single(QString::fromUtf8("Сохранить в файл")),
			st::settingsButton,
			{ &st::menuIconDownload }
		)->setClickedCallback([=] {
			SaveColorsToFile(controller);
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

#include "ayu/ui/settings/settings_look.h"

#include "lang_auto.h"
#include "ayu/ui/components/message_preview.h"
#include "ayu/ui/settings/ayu_builder.h"
#include "ayu/ui/settings/settings_appearance.h"
#include "ayu/ui/settings/settings_ayu_utils.h"
#include "ayu/ayu_settings.h"
#include "settings/sections/settings_chat.h"
#include "settings/sections/settings_main.h"
#include "settings/settings_builder.h"
#include "settings/settings_common.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/vertical_list.h"
#include "window/window_session_controller.h"

#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"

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

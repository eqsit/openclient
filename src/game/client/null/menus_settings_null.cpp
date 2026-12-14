#include <base/color.h>
#include <base/math.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/config.h>
#include <engine/shared/client_profile.h>
#include <engine/console.h>
#include <engine/font_icons.h>
#include <engine/graphics.h>
#include <engine/shared/config.h>
#include <engine/textrender.h>

#include <generated/client_data.h>

#include <game/client/components/menus.h>
#include <game/client/gameclient.h>
#include <game/client/animstate.h>
#include <game/client/lineinput.h>
#include <game/client/render.h>
#include <game/client/null/style.h>
#include <game/client/null/tier.h>
#include <game/client/ui.h>
#include <game/client/ui_scrollregion.h>
#include <game/localization.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>

namespace {

const char *NullConfigHelp(const char *pName, const char *pFallback)
{
// Console help appends numeric defaults, which are not translation keys.
#define MACRO_CONFIG_INT(Name, Script, Def, Min, Max, Flags, Desc) if(str_comp(pName, #Script) == 0) return Localize(Desc);
#define MACRO_CONFIG_STR(Name, Script, Len, Def, Flags, Desc) if(str_comp(pName, #Script) == 0) return Localize(Desc);
#define MACRO_CONFIG_COL(Name, Script, Def, Flags, Desc) if(str_comp(pName, #Script) == 0) return Localize(Desc);
#include "null_variables.h"
#undef MACRO_CONFIG_INT
#undef MACRO_CONFIG_STR
#undef MACRO_CONFIG_COL
	return Localize(pFallback);
}

constexpr float MARGIN = 10.0f;
constexpr float LINE_SIZE = 20.0f;
constexpr float LINE_SPACING = 2.0f;
constexpr float TITLE_SIZE = 15.0f;
constexpr float BLURB_SIZE = 11.0f;
constexpr float BANNER_HEIGHT = 44.0f;
constexpr float BANNER_STRIP_HEIGHT = 5.0f;
constexpr float TAB_HEIGHT = 26.0f;
constexpr float TAB_RULE_HEIGHT = 2.0f;
constexpr float ICON_SIZE = 20.0f;
constexpr float SWITCH_WIDTH = 26.0f;
constexpr float SWITCH_HEIGHT = 13.0f;
constexpr float COLOR_LINE_SIZE = 25.0f;
constexpr float COLOR_LABEL_SIZE = 13.0f;
constexpr float COLOR_LINE_SPACING = 5.0f;

// How far a group is set in when it belongs to the one above it, and where the
// guide line down its side runs.
constexpr float INDENT = 20.0f;
constexpr float GUIDE_OFFSET = 8.0f;

// One column, and no wider than this however much room there is. Hierarchy is
// read down a page; spread across two columns an indented block stops meaning
// "inside the thing above it" and starts meaning nothing at all.
constexpr float COLUMN_WIDTH = 560.0f;

// And what a two column page gets. Not twice the single width - each side has to
// stay narrow enough that a slider and its label read as one line rather than as a
// label and, somewhere off to the right, a bar.
constexpr float DOUBLE_WIDTH = 780.0f;

// Title, the gap under it, and up to two lines of description. The gap is generous -
// a title sitting right on top of its description reads as one cramped block - and the
// description gets two lines because several of them, especially once translated, do
// not fit on one and were being clipped mid-sentence. The switch, gear and badge all
// anchor to the top (the title line), so the extra height only ever grows downward
// under the text and never shifts them.
constexpr float TITLE_BLURB_GAP = 6.0f;
constexpr float BLURB_LINES = 2.0f;
constexpr float CARD_HEADER = TITLE_SIZE + TITLE_BLURB_GAP + BLURB_LINES * BLURB_SIZE;

// A page per feature, plus one for what the client tells you about itself.
//
// Six pages of loose groups became five of nested ones. What somebody arrives
// wanting is a feature; the dozen numbers describing how that feature behaves
// are things they may go looking for afterwards, and putting those on the page as
// five more headings of equal weight is how a settings screen becomes a wall.
enum
{
	PAGE_SURVIVAL = 0,
	PAGE_COMBAT,
	PAGE_AIMBOT,
	PAGE_VISION,
	PAGE_MISC,
	PAGE_BINDS,
	PAGE_DIAGNOSTICS,
	PAGE_WARLIST,
	NUM_PAGES,
};

// Where a page puts its blocks.
//
// One column was the rule and the reasoning behind it is still right, but it was
// reasoning about NESTED groups: hierarchy is read down a page, and an indented
// block spread across two columns stops meaning "inside the thing above it".
//
// It says nothing about groups that are siblings. A page of independent features -
// each its own switch, none inside another - has no hierarchy to destroy, and
// stacking a dozen of them in one column only means half the screen is empty and
// the other half needs scrolling.
//
// So: nesting decides. Survival nests and stays single. Misc and Vision are flat
// and get two.
enum
{
	LAYOUT_SINGLE = 0,
	LAYOUT_DOUBLE,
};

/**
 * One block, and everything it has to remember between frames.
 *
 * Shut to start with. A page of thirty slider bars is a page nobody can read -
 * the eye has nothing to land on and every group looks like every other group -
 * so what a page shows first is its headings.
 */
struct CCard
{
	bool m_Open = false;
	float m_Anim = 0.0f;
	float m_Switch = 0.0f;

	/**
	 * Whether this block is here at all, and how far through arriving or leaving.
	 *
	 * Separate from m_Anim, which is the drawer. A nested block has two independent
	 * reasons to be a certain height - its own contents may be folded away, and the
	 * whole block may not belong on the page because the thing it is part of is shut
	 * or switched off - and collapsing those into one value is what made a child
	 * stand at full height while its parent closed and then vanish in a single
	 * frame. This is the second reason, and it scales the block including its
	 * heading, so leaving reads as being folded into the parent rather than as
	 * something disappearing.
	 */
	float m_Live = 1.0f;
	CButtonContainer m_Gear;
	CButtonContainer m_Reset;
	CButtonContainer m_Toggle;
};

/**
 * Everything about a block except what is inside it.
 *
 * Gathered into one thing because the argument list had reached nine, and a call
 * with nine arguments is unreadable exactly where being readable matters - at the
 * place that says what a group is called and what it is for.
 */
struct CCardSpec
{
	CCard *m_pCard = nullptr;
	const char *m_pTitle = nullptr;
	const char *m_pBlurb = nullptr;

	// Zero for a feature, one for a group belonging to the feature above it.
	int m_Indent = 0;

	// The one setting the group is about, if it has one. Given here it appears as
	// a switch on the heading, so switching a feature on never means first opening
	// the drawer of numbers that describe how it behaves.
	int *m_pToggle = nullptr;
	const char *m_pToggleName = nullptr;

	// Whether another group follows at the same depth. Only decides whether the
	// guide line carries on through the gap below, which is the difference between
	// one line down the side and a column of dashes.
	bool m_Last = false;

	// How much of the content stays on show while the group is shut, in pixels, and
	// only while its feature is switched on.
	//
	// Shutting a group is for putting away the dozen numbers describing HOW a
	// feature behaves. It is not for putting away the choice of WHICH behaviour -
	// that is a thing you change while you are playing, and having to open a drawer
	// to reach it makes it a setting you do not use. So a card can keep its first
	// row standing and fold away only what is under it.
	float m_Peek = 0.0f;

	/**
	 * Whether this block is simply open, with no drawer to work.
	 *
	 * A drawer is worth having when what is inside it is a dozen numbers describing
	 * HOW something behaves - those are things you go looking for occasionally and
	 * do not want on the page the rest of the time. It is worth nothing at all when
	 * what is inside is four checkboxes, and it is actively confusing: a heading you
	 * can open reads as a feature that can be switched on, so "Other" grows a switch
	 * it does not have and its contents look like settings of something called
	 * Other rather than four unrelated things.
	 *
	 * So the drawer is for depth, not for tidiness. A list of switches is a list of
	 * switches and is shown as one.
	 */
	bool m_Plain = false;

	/**
	 * A word stamped beside the heading, or nullptr.
	 *
	 * For saying out loud what a comment cannot: that a feature is not finished. A
	 * setting whose description explains its limitations is a setting nobody reads
	 * the description of; a word in the heading is read whether anybody wanted to or
	 * not, which is the point of putting it there.
	 */
	const char *m_pBadge = nullptr;

	/**
	 * The feature bit this whole card needs, or 0 for one everybody has.
	 *
	 * When the account does not hold it, the card is shown but sealed: an ELITE
	 * mark where the switch would be, the drawer closed and unopenable, the toggle
	 * and reset inert, and the body never drawn. Shown rather than hidden on
	 * purpose - a locked row is the shop window, the thing that tells a Plus user
	 * exactly what Elite adds. The runtime gate in the component is the real lock;
	 * this is the same truth made visible so the menu never lets somebody toggle a
	 * thing that will not run.
	 */
	int m_Feature = 0;

	/**
	 * A feature the DRAWER needs while the card itself is free, or 0.
	 *
	 * For Never Die: the survival core is Plus, but the dozen numbers that tune it
	 * are Elite. So the card opens and its switch works, and only the contents are
	 * sealed - drawn, dimmed, and not editable, behind an ELITE mark.
	 */
	int m_DrawerFeature = 0;
	bool m_ComingSoon = false;
};

float Lines(int Count)
{
	return Count * (LINE_SIZE + LINE_SPACING);
}

} // namespace

void CMenus::RenderSettingsNull(CUIRect MainView)
{
	const CNullStyle &Style = GameClient()->m_NullStyle;
	const float Ease = std::clamp(Client()->RenderFrameTime() * 16.0f, 0.0f, 1.0f);

	static int s_Page = PAGE_SURVIVAL;
	{
		// ---------------------------------------------------------------- banner --

		CUIRect Banner, BannerStrip;
		MainView.HSplitTop(BANNER_HEIGHT, &Banner, &MainView);
		Banner.HSplitBottom(BANNER_STRIP_HEIGHT, &Banner, &BannerStrip);
		Style.Rule(BannerStrip);

		CUIRect Wordmark, Readout, ResetButton;
		Banner.VSplitLeft(160.0f, &Wordmark, &Readout);
		Readout.VSplitRight(150.0f, &Readout, &ResetButton);
		Readout.VSplitRight(MARGIN, &Readout, nullptr);
		ResetButton.HMargin((ResetButton.h - 24.0f) / 2.0f, &ResetButton);

		constexpr float NameSize = 28.0f;
		CUIRect VerTag;
		Wordmark.VSplitLeft(TextRender()->TextWidth(NameSize, "NULL"), &Wordmark, &VerTag);
		Style.Wordmark(Wordmark, NameSize, false);

		// The client version beside the wordmark, as a small rounded chip rather than loose
		// gold text - so it reads as a deliberate label instead of something tacked on.
		VerTag.VSplitLeft(9.0f, nullptr, &VerTag);
		char aVer[16];
		str_format(aVer, sizeof(aVer), "v%s", NULL_VERSION);
		constexpr float VerSize = 11.0f;
		CUIRect Chip = VerTag;
		Chip.w = TextRender()->TextWidth(VerSize, aVer) + 12.0f;
		Chip.HMargin(std::max(0.0f, (VerTag.h - (VerSize + 8.0f)) / 2.0f), &Chip);
		Chip.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.08f), IGraphics::CORNER_ALL, 4.0f);
		SLabelProperties VerProps;
		VerProps.SetColor(ColorRGBA(0.82f, 0.90f, 1.0f, 0.72f));
		VerProps.m_EnableWidthCheck = false;
		Ui()->DoLabel(&Chip, aVer, VerSize, TEXTALIGN_MC, VerProps);

		static CButtonContainer s_ResetButton;
		if(DoButton_Menu(&s_ResetButton, Localize("Reset all"), 0, &ResetButton))
		{
			PopupConfirm(Localize("Reset Null settings"),
				Localize("Reset every Null setting to its default value?"),
				Localize("Reset"), Localize("Cancel"), &CMenus::ResetSettingsNull);
		}

		char aReadout[192];
		char aPath[48];
		if(g_Config.m_NullPathLiner)
			str_format(aPath, sizeof(aPath), Localize("path: %d ticks"), g_Config.m_NullPathLinerTicks);
		else
			str_copy(aPath, Localize("path: off"), sizeof(aPath));
		str_format(aReadout, sizeof(aReadout), "%s  ·  %s  ·  %s",
			g_Config.m_NullGodMode ? Localize("god mode: on") : Localize("god mode: off"),
			g_Config.m_NullFlyMode ? Localize("fly mode: on") : Localize("fly mode: off"),
			aPath);
		SLabelProperties ReadoutProps;
		ReadoutProps.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.5f));
		Ui()->DoLabel(&Readout, aReadout, 12.0f, TEXTALIGN_MR, ReadoutProps);

		// -------------------------------------------------------------- tab bar --

		MainView.HSplitTop(MARGIN, nullptr, &MainView);
		CUIRect TabBar, TabRule;
		MainView.HSplitTop(TAB_HEIGHT, &TabBar, &MainView);
		MainView.HSplitTop(TAB_RULE_HEIGHT, &TabRule, &MainView);
		MainView.HSplitTop(MARGIN, nullptr, &MainView);


		const char *apPageNames[NUM_PAGES];
		apPageNames[PAGE_SURVIVAL] = Localize("Survival");
		apPageNames[PAGE_COMBAT] = Localize("Combat");
		apPageNames[PAGE_AIMBOT] = Localize("Aimbot");
		apPageNames[PAGE_VISION] = Localize("Vision");
		apPageNames[PAGE_MISC] = Localize("Misc");
		apPageNames[PAGE_BINDS] = Localize("Binds");
		apPageNames[PAGE_DIAGNOSTICS] = Localize("Diagnostics");
		apPageNames[PAGE_WARLIST] = Localize("Warlist");

		TabRule.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.10f), IGraphics::CORNER_NONE, 0.0f);

		static CButtonContainer s_aTabButtons[NUM_PAGES];
		CUIRect Tabs = TabBar;
		CUIRect aTabRects[NUM_PAGES];
		const float TabWidth = Tabs.w / static_cast<float>(NUM_PAGES);
		for(int Page = 0; Page < NUM_PAGES; Page++)
		{
			Tabs.VSplitLeft(TabWidth, &aTabRects[Page], &Tabs);
			CUIRect Tab = aTabRects[Page];

			if(Ui()->DoButtonLogic(&s_aTabButtons[Page], 0, &Tab, BUTTONFLAG_LEFT))
				s_Page = Page;

			const bool Active = s_Page == Page;
			const bool Hot = Ui()->HotItem() == &s_aTabButtons[Page];
			if(Hot && !Active)
				Tab.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.06f), IGraphics::CORNER_T, 6.0f);

			SLabelProperties Props;
			Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, Active ? 1.0f : (Hot ? 0.8f : 0.5f)));
			Ui()->DoLabel(&Tab, apPageNames[Page], 14.0f, TEXTALIGN_MC, Props);
		}

		static float s_MarkerX = -1.0f;
		static float s_MarkerW = 0.0f;
		if(s_MarkerX < 0.0f)
		{
			s_MarkerX = aTabRects[s_Page].x;
			s_MarkerW = aTabRects[s_Page].w;
		}
		s_MarkerX += (aTabRects[s_Page].x - s_MarkerX) * Ease;
		s_MarkerW += (aTabRects[s_Page].w - s_MarkerW) * Ease;

		Graphics()->TextureClear();
		Graphics()->QuadsBegin();
		{
			const ColorRGBA Left = Style.Accent(0.15f);
			const ColorRGBA Right = Style.Accent(0.85f);
			Graphics()->SetColor4(Left, Right, Left, Right);
			const IGraphics::CQuadItem Marker(s_MarkerX + s_MarkerW * 0.12f, TabRule.y,
				s_MarkerW * 0.76f, TabRule.h);
			Graphics()->QuadsDrawTL(&Marker, 1);
		}
		Graphics()->QuadsEnd();

	}

	// ------------------------------------------------------------- controls --

	const auto Explain = [&](const char *pName) -> const char * {
		if(pName == nullptr)
			return nullptr;
		const IConsole::ICommandInfo *pInfo = Console()->GetCommandInfo(pName, CFGFLAG_CLIENT, false);
		// Localize the tooltip. The help text is a config-variable description (see
		// null_variables.h), not a Localize() literal the extractor would see, so its
		// translations are added to the language files by hand and looked up here at
		// runtime by the English string.
		return pInfo != nullptr ? NullConfigHelp(pName, pInfo->Help()) : nullptr;
	};

	// A single option that belongs to a higher tier than the card around it - the
	// row-level echo of the card lock. Whether the account is missing the feature,
	// and a small gold lock glyph to say so, drawn at the right of a row.
	const auto SubLocked = [&](int Feature) -> bool {
		return Feature != 0 && !GameClient()->m_NullAuth.Feature(Feature);
	};
	const auto DrawSubLock = [&](CUIRect Row, float Size) {
		CUIRect Lock;
		Row.VSplitRight(Size + 3.0f, nullptr, &Lock);
		SLabelProperties Props;
		Props.SetColor(ColorRGBA(1.0f, 0.80f, 0.20f, 0.9f));
		Props.m_EnableWidthCheck = false;
		TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
		Ui()->DoLabel(&Lock, FontIcon::LOCK, Size, TEXTALIGN_MC, Props);
		TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
	};

	// pLabel's own control, unless the account is missing Feature - then the row is
	// shown dimmed with a lock and cannot be toggled, the same shop-window rule the
	// whole-card lock follows, one row down.
	const auto CheckBox = [&](CUIRect *pView, int *pValue, const char *pName, const char *pLabel, int Feature = 0) {
		CUIRect Button;
		pView->HSplitTop(LINE_SIZE, &Button, pView);
		pView->HSplitTop(LINE_SPACING, nullptr, pView);
		if(SubLocked(Feature))
		{
			// Show the real checkbox, so it reads as the option it is, then take back
			// any hot claim it made so it cannot be toggled, and stamp it with a lock.
			const void *pHotBefore = Ui()->NextHotItem();
			DoButton_CheckBox(pValue, pLabel, *pValue, &Button);
			Ui()->SetHotItem(pHotBefore);
			DrawSubLock(Button, 10.0f);
			return;
		}
		if(DoButton_CheckBox(pValue, pLabel, *pValue, &Button))
			*pValue ^= 1;
		if(const char *pHelp = Explain(pName))
			Ui()->DoToolTip(pValue, &Button, pHelp, 260.0f);
	};

	// A label and a box to type in, for the settings that are text rather than a
	// quantity or a choice. The label sits beside it rather than above, because a
	// block here is a stack of rows and a two-row control breaks that rhythm for no
	// gain at this width.
	const auto TextField = [&](CUIRect *pView, CLineInput *pInput, const char *pName,
				   const char *pLabel, const char *pEmpty) {
		CUIRect Row, Label, Box;
		pView->HSplitTop(LINE_SIZE, &Row, pView);
		pView->HSplitTop(LINE_SPACING, nullptr, pView);
		Row.VSplitLeft(Row.w * 0.45f, &Label, &Box);
		Box.VSplitLeft(6.0f, nullptr, &Box);

		Ui()->DoLabel(&Label, pLabel, 13.0f, TEXTALIGN_ML);
		pInput->SetEmptyText(pEmpty);
		Ui()->DoEditBox(pInput, &Box, 12.0f);
		if(const char *pHelp = Explain(pName))
			Ui()->DoToolTip(pInput, &Row, pHelp, 260.0f);
	};

	const auto Slider = [&](CUIRect *pView, int *pValue, const char *pName, const char *pLabel, int Min, int Max, const char *pSuffix) {
		CUIRect Button;
		pView->HSplitTop(LINE_SIZE, &Button, pView);
		pView->HSplitTop(LINE_SPACING, nullptr, pView);
		Ui()->DoScrollbarOption(pValue, pValue, &Button, pLabel, Min, Max, &CUi::ms_LinearScrollbarScale, 0u, pSuffix);
		if(const char *pHelp = Explain(pName))
			Ui()->DoToolTip(pValue, &Button, pHelp, 260.0f);
	};

	// Two or three named things side by side, rather than a scrollbar with numbers
	// on it. A slider is for a quantity; a mode is a choice, and reading "1" and
	// having to remember what 1 meant is the settings screen doing none of its job.
	// Base is where this row starts counting, so a setting with more options than
	// fit across a panel can be laid out as two rows of three rather than as six
	// slivers with the words cut off. The row is still one control; it has simply
	// been folded.
	const auto Choice = [&](CUIRect *pView, int *pValue, const char *pName,
				std::initializer_list<const char *> Options, int Base = 0,
				int LockFeature = 0, int LockOption = -1) {
		CUIRect Row;
		pView->HSplitTop(LINE_SIZE, &Row, pView);
		pView->HSplitTop(LINE_SPACING, nullptr, pView);

		// One option can belong to a higher tier: it is shown but cannot be picked, so
		// a Free user sees "only who holds you" exists without being able to select it.
		const bool ChoiceLocked = SubLocked(LockFeature);
		const int Count = (int)Options.size();
		// -2 keeps the final (legacy) option available and locks new styles.
		if(ChoiceLocked && LockOption == -2 && *pValue != Base + Count - 1)
			*pValue = Base + Count - 1;
		// If the stored pick is the locked option, move it to an allowed one - so a
		// Free default of "only who holds you" lands on "Anyone holding a hammer" and the
		// row shows a real selection rather than nothing (gameplay follows the value).
		if(ChoiceLocked && LockOption >= 0 && *pValue == Base + LockOption)
		{
			const int Fallback = LockOption == 0 ? 1 : 0;
			if(Fallback < Count)
				*pValue = Base + Fallback;
		}
		const float Width = Row.w / (float)Count;
		int Index = 0;
		for(const char *pOption : Options)
		{
			CUIRect Button;
			Row.VSplitLeft(Width, &Button, &Row);
			CUIRect Inner = Button;
			Inner.VMargin(1.0f, &Inner);

			const bool Active = *pValue == Base + Index;
			const bool OptLocked = ChoiceLocked && (LockOption == -2 ? Index != Count - 1 : Index == LockOption);
			// One container per option per setting, and they have to be distinct
			// addresses or the UI treats every button in the row as the same one.
			// Keyed on the setting NAME, not its value address: two settings whose ints
			// sit next to each other in the config (null_serial_pick and
			// null_serial_pick_dummy, say) hash to overlapping windows off the address and
			// steal each other's clicks, which is exactly the bug that had the dummy
			// serial killer's targeting buttons dead. The name is unique per control, so
			// the windows never overlap. Base is in the key too, so the second row of a
			// folded control does not land on the first row's containers.
			static CButtonContainer s_aIds[256];
			uintptr_t Key = 1469598103934665603ull; // FNV-1a of the setting name
			for(const char *pByte = pName; pByte != nullptr && *pByte != '\0'; pByte++)
				Key = (Key ^ (unsigned char)*pByte) * 1099511628211ull;
			CButtonContainer *pId = &s_aIds[(Key + (unsigned)Base + (unsigned)Index) % std::size(s_aIds)];

			if(!OptLocked && Ui()->DoButtonLogic(pId, 0, &Inner, BUTTONFLAG_LEFT))
				*pValue = Base + Index;

			// Opaque enough to read against a map.
			//
			// The panel behind this is deliberately see-through, which is fine for a
			// slider - it has a bar and a number and both are large. A word on a
			// tinted pane is not: whatever is moving underneath it goes straight
			// through the letters. So the button brings its own ground, dark rather
			// than lighter, and the text on the selected one is white at full
			// strength instead of a percentage of it.
			const bool Hot = !OptLocked && Ui()->HotItem() == pId;
			Inner.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, Active && !OptLocked ? 0.55f : (Hot ? 0.45f : 0.35f)),
				IGraphics::CORNER_ALL, 3.0f);
			if(Active && !OptLocked)
				Inner.Draw(ColorRGBA(0.35f, 1.0f, 0.65f, 0.22f), IGraphics::CORNER_ALL, 3.0f);

			SLabelProperties Props;
			Props.SetColor(OptLocked ? ColorRGBA(1.0f, 1.0f, 1.0f, 0.40f) :
					        Active ? ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f) :
							 ColorRGBA(1.0f, 1.0f, 1.0f, Hot ? 0.9f : 0.7f));
			Ui()->DoLabel(&Inner, pOption, 12.0f, TEXTALIGN_MC, Props);
			if(OptLocked)
				DrawSubLock(Inner, 9.0f);
			Index++;
		}
		// Offset by Base, so a folded control does not register two tooltips under
		// one id and have the second quietly replace the first.
		if(const char *pHelp = Explain(pName))
			Ui()->DoToolTip((const char *)pValue + Base, &Row, pHelp, 260.0f);
	};

	// The six things the aimbot can be asked to aim, shown as what they are.
	//
	// A row of six checkboxes labelled Hammer, Pistol, Shotgun would work and would
	// be worse, because a weapon already has a picture and everybody playing this
	// game reads it faster than its name. The hook is in the row for the same reason
	// it is in the feature at all - it is a thing you aim - even though it is not a
	// weapon, and it is drawn with its own head rather than borrowed from a gun.
	const auto WeaponStrip = [&](CUIRect *pView) {
		struct SEntry
		{
			int *m_pValue;
			const char *m_pName;
			const char *m_pLabel;
			int m_Weapon;
			int m_Feature; // 0 = everyone; else the bit that unlocks this weapon
		};
		const SEntry aEntries[] = {
			{&g_Config.m_NullAimbotHook, "null_aimbot_hook", Localize("Hook"), -1, 0},
			{&g_Config.m_NullAimbotHammer, "null_aimbot_hammer", Localize("Hammer"), WEAPON_HAMMER, 0},
			{&g_Config.m_NullAimbotGun, "null_aimbot_gun", Localize("Pistol"), WEAPON_GUN, 0},
			{&g_Config.m_NullAimbotShotgun, "null_aimbot_shotgun", Localize("Shotgun"), WEAPON_SHOTGUN, CNullAuth::FEATURE_AIM_SHOTGUN},
			{&g_Config.m_NullAimbotGrenade, "null_aimbot_grenade", Localize("Grenade"), WEAPON_GRENADE, CNullAuth::FEATURE_AIM_BOMB},
			{&g_Config.m_NullAimbotLaser, "null_aimbot_laser", Localize("Laser"), WEAPON_LASER, CNullAuth::FEATURE_AIM_LASER},
		};

		constexpr float STRIP_HEIGHT = 46.0f;
		CUIRect Row;
		pView->HSplitTop(STRIP_HEIGHT, &Row, pView);
		pView->HSplitTop(LINE_SPACING, nullptr, pView);

		const float Width = Row.w / (float)std::size(aEntries);
		for(size_t i = 0; i < std::size(aEntries); i++)
		{
			const SEntry &Entry = aEntries[i];
			CUIRect Button;
			Row.VSplitLeft(Width, &Button, &Row);
			Button.Margin(2.0f, &Button);

			// A weapon the tier does not include is shown but cannot be switched on -
			// the shop window for what the aimbot gains a notch up. Drawn as off with a
			// lock over it, whatever the stored value is, and the runtime gate refuses
			// it anyway.
			const bool Locked = SubLocked(Entry.m_Feature);
			const bool On = *Entry.m_pValue != 0 && !Locked;
			// One strip does both jobs now. A click SELECTS this weapon, opening its own
			// settings below - the middle "which weapon" row and the top "on/off" row are
			// the same row. Green says that weapon's aim is switched on (a checkbox in its
			// settings flips it); a bright underline says it is the one being edited.
			const bool Selected = (int)i == g_Config.m_NullAimbotWeaponSel;
			static CButtonContainer s_aIds[8];
			CButtonContainer *pId = &s_aIds[i];
			if(!Locked && Ui()->DoButtonLogic(pId, 0, &Button, BUTTONFLAG_LEFT))
				g_Config.m_NullAimbotWeaponSel = (int)i;

			const bool Hot = !Locked && Ui()->HotItem() == pId;
			Button.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, Selected ? 0.60f : (Hot ? 0.45f : 0.30f)),
				IGraphics::CORNER_ALL, 3.0f);
			if(On)
				Button.Draw(ColorRGBA(0.35f, 1.0f, 0.65f, 0.20f), IGraphics::CORNER_ALL, 3.0f);
			// A strip at the very bottom is reserved for the "being edited" underline, so the
			// icon and its name sit ABOVE it and the bright line never runs through the weapon's
			// letters. Reserved whether or not this one is selected, so every button keeps the
			// same icon and caption position.
			CUIRect Content = Button;
			CUIRect AccentArea;
			Content.HSplitBottom(3.0f, &Content, &AccentArea);
			if(Selected && !Locked)
			{
				CUIRect Bar = AccentArea;
				Bar.VMargin(5.0f, &Bar);
				Bar.Draw(ColorRGBA(0.55f, 0.85f, 1.0f, 0.95f), IGraphics::CORNER_B, 2.0f);
			}

			CUIRect Icon, Caption;
			Content.HSplitBottom(11.0f, &Icon, &Caption);

			// The picture, at the sprite's own proportions. A weapon squeezed into a
			// square is a weapon nobody recognises, which loses the only advantage a
			// picture had over the word underneath it.
			const float Alpha = On ? 1.0f : (Selected || Hot ? 0.7f : 0.4f);
			const float Fit = std::min(Icon.w - 6.0f, Icon.h - 4.0f);

			if(Entry.m_Weapon < 0)
			{
				// The hook is a head on a chain, and drawn as a head alone it is an
				// unreadable little claw. A short run of chain going off to the left
				// says what it is before the word underneath has to.
				// Laid out from one left edge rather than from two offsets about the
				// centre, which is what left a gap between the two halves: the chain
				// ended where the head was measured from and the head was then pushed
				// half a chain further right, so the space between them was exactly
				// that push. They are one object and are placed as one, with a pixel
				// of overlap so the seam does not show.
				const float Head = Fit * 0.55f;
				const float Chain = Fit * 0.9f;
				const float Left = Icon.x + (Icon.w - (Chain + Head)) / 2.0f;
				const float Cy = Icon.y + Icon.h / 2.0f;

				Graphics()->TextureSet(GameClient()->m_GameSkin.m_SpriteHookChain);
				Graphics()->QuadsBegin();
				Graphics()->SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, Alpha * 0.85f));
				const IGraphics::CQuadItem Link(Left, Cy - Head / 4.0f, Chain + 1.0f, Head / 2.0f);
				Graphics()->QuadsDrawTL(&Link, 1);
				Graphics()->QuadsEnd();

				Graphics()->TextureSet(GameClient()->m_GameSkin.m_SpriteHookHead);
				Graphics()->QuadsBegin();
				Graphics()->SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, Alpha));
				const IGraphics::CQuadItem Quad(Left + Chain, Cy - Head / 2.0f, Head, Head);
				Graphics()->QuadsDrawTL(&Quad, 1);
				Graphics()->QuadsEnd();
			}
			else
			{
				Graphics()->TextureSet(GameClient()->m_GameSkin.m_aSpriteWeapons[Entry.m_Weapon]);
				Graphics()->QuadsBegin();
				Graphics()->SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, Alpha));

				float ScaleX = 1.0f;
				float ScaleY = 1.0f;
				Graphics()->GetSpriteScale(g_pData->m_Weapons.m_aId[Entry.m_Weapon].m_pSpriteBody, ScaleX, ScaleY);
				const float IconW = Fit * (ScaleX >= ScaleY ? 1.0f : ScaleX / ScaleY);
				const float IconH = Fit * (ScaleY >= ScaleX ? 1.0f : ScaleY / ScaleX);
				const IGraphics::CQuadItem Quad(Icon.x + (Icon.w - IconW) / 2.0f,
					Icon.y + (Icon.h - IconH) / 2.0f, IconW, IconH);
				Graphics()->QuadsDrawTL(&Quad, 1);
				Graphics()->QuadsEnd();
			}

			SLabelProperties Props;
			Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, On || Selected ? 0.9f : 0.5f));
			Ui()->DoLabel(&Caption, Entry.m_pLabel, 9.0f, TEXTALIGN_MC, Props);

			// A gold lock over the weapon it cannot use, centred so it reads at a glance.
			if(Locked)
			{
				SLabelProperties LockProps;
				LockProps.SetColor(ColorRGBA(1.0f, 0.80f, 0.20f, 0.95f));
				LockProps.m_EnableWidthCheck = false;
				TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
				Ui()->DoLabel(&Icon, FontIcon::LOCK, 14.0f, TEXTALIGN_MC, LockProps);
				TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
			}

			if(const char *pHelp = Explain(Entry.m_pName))
				Ui()->DoToolTip(pId, &Button, pHelp, 260.0f);
		}
	};

	const auto IconButton = [&](CButtonContainer *pId, const CUIRect *pRect, const char *pIcon, float Alpha, const char *pTooltip) {
		const bool Clicked = Ui()->DoButtonLogic(pId, 0, pRect, BUTTONFLAG_LEFT) != 0;
		SLabelProperties Props;
		Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, Alpha * Ui()->ButtonColorMul(pId)));
		Props.m_EnableWidthCheck = false;
		TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
		TextRender()->SetRenderFlags(ETextRenderFlags::TEXT_RENDER_FLAG_ONLY_ADVANCE_WIDTH | ETextRenderFlags::TEXT_RENDER_FLAG_NO_X_BEARING | ETextRenderFlags::TEXT_RENDER_FLAG_NO_Y_BEARING | ETextRenderFlags::TEXT_RENDER_FLAG_NO_OVERSIZE);
		Ui()->DoLabel(pRect, pIcon, 12.0f, TEXTALIGN_MC, Props);
		TextRender()->SetRenderFlags(0);
		TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
		if(pTooltip != nullptr)
			Ui()->DoToolTip(pId, pRect, pTooltip);
		return Clicked;
	};

	// The warlist page owns its whole area: three panels with their own scroll lists and
	// skin rendering, nothing like the card grid the other pages share. Branch before the
	// card scroll region so none of that machinery ever touches it.
	if(s_Page == PAGE_WARLIST)
	{
		RenderSettingsNullWarlist(MainView);
		return;
	}

	static CScrollRegion s_ScrollRegion;
	CScrollRegionParams ScrollParams;
	ScrollParams.m_ScrollUnit = 6.0f * LINE_SIZE;
	s_ScrollRegion.Begin(&MainView, &ScrollParams);

	// Whether the feature the last top level block belongs to is switched on. The
	// blocks under it are its settings, and settings for something that is off are
	// not settings, they are furniture.
	static bool s_ParentOn = true;
	static bool s_ParentOpen = true;

	const auto Card = [&](CUIRect *pColumn, const CCardSpec &Spec, float ContentHeight,
			      std::initializer_list<const char *> Settings,
			      const std::function<void(CUIRect)> &RenderContent) {
		CCard *pCard = Spec.m_pCard;
		if(pCard == nullptr)
			return;
		const char *pTitle = Spec.m_pTitle != nullptr ? Spec.m_pTitle : "";

		// Whether this account holds what the card needs. A locked card is shown but
		// sealed - see CCardSpec::m_Feature. Read once here and obeyed throughout.
		const bool Locked = Spec.m_ComingSoon || (Spec.m_Feature != 0 && !GameClient()->m_NullAuth.Feature(Spec.m_Feature));
		const bool DrawerLocked = Spec.m_DrawerFeature != 0 && !GameClient()->m_NullAuth.Feature(Spec.m_DrawerFeature);

		if(Spec.m_Plain)
			pCard->m_Open = true;

		// A sealed card never opens, whatever else it is. Overrides the plain-block
		// force above, because a plain block that is locked must still not spill its
		// contents onto the page.
		if(Locked)
			pCard->m_Open = false;

		// A group that belongs to something switched off has nothing to say.
		//
		// Nesting was gated on the parent's open animation alone, so turning a
		// FEATURE off left its children standing at full height until the parent
		// happened to be closed as well - a block of settings for something that is
		// no longer running, and on the way out it collapses in a lump because
		// nothing was folding it. Shut them as the switch goes, and their own
		// animation carries them away in step with the parent's.
		// Two questions, not one: does this block belong on the page at all, and is
		// its own drawer open. A child belongs while the thing above it is both
		// switched on and open, and the moment either stops being true it starts
		// leaving - drawer folding and heading shrinking together, in step with the
		// parent, instead of standing full height until the parent has finished and
		// then being cut.
		const bool Wanted = Spec.m_Indent == 0 || (s_ParentOn && s_ParentOpen);
		if(!Wanted)
			pCard->m_Open = false;
		if(Spec.m_Indent == 0)
		{
			s_ParentOn = Spec.m_pToggle == nullptr || *Spec.m_pToggle != 0;
			s_ParentOpen = pCard->m_Open;
		}

		pCard->m_Live += ((Wanted ? 1.0f : 0.0f) - pCard->m_Live) * Ease;
		if(std::abs(pCard->m_Live - (Wanted ? 1.0f : 0.0f)) < 0.002f)
			pCard->m_Live = Wanted ? 1.0f : 0.0f;
		if(pCard->m_Live <= 0.001f)
			return;
		const float Live = pCard->m_Live * pCard->m_Live * (3.0f - 2.0f * pCard->m_Live);

		pCard->m_Anim += ((pCard->m_Open ? 1.0f : 0.0f) - pCard->m_Anim) * Ease;
		if(std::abs(pCard->m_Anim - (pCard->m_Open ? 1.0f : 0.0f)) < 0.002f)
			pCard->m_Anim = pCard->m_Open ? 1.0f : 0.0f;
		const float Reveal = pCard->m_Anim * pCard->m_Anim * (3.0f - 2.0f * pCard->m_Anim);

		// The part that never folds away, while the feature is on. Switched off there
		// is nothing to choose between, so it goes with everything else.
		const bool ShowPeek = Spec.m_Peek > 0.0f &&
				      (Spec.m_pToggle == nullptr || *Spec.m_pToggle != 0);
		const float Peek = (ShowPeek && !Locked) ? Spec.m_Peek : 0.0f;
		const float Shown = mix(Peek, ContentHeight, Reveal);

		const bool On = Spec.m_pToggle != nullptr && *Spec.m_pToggle != 0;
		pCard->m_Switch += ((On ? 1.0f : 0.0f) - pCard->m_Switch) * Ease;
		const int EliteBits = CNullAuth::FEATURE_SERIAL | CNullAuth::FEATURE_DUMMY |
			CNullAuth::FEATURE_WALLBOUNCE | CNullAuth::FEATURE_NEVERDIE_SPEND |
			CNullAuth::FEATURE_AIM_KNOCK | CNullAuth::FEATURE_AUTOGRENADE | CNullAuth::FEATURE_TAS | CNullAuth::FEATURE_V4;
		const bool Elite = Locked && (Spec.m_Feature & EliteBits) != 0;
		const char *pBadge = (Spec.m_ComingSoon || (Locked && Spec.m_Feature == CNullAuth::FEATURE_PAID_HOOKS)) ? "Requires Paid Elite Access" : Locked ? (Elite ? "ELITE" : "PLUS") : Spec.m_pBadge;
		constexpr float BADGE_SIZE = 10.0f;
		const float LockW = Locked ? TextRender()->TextWidth(BADGE_SIZE, FontIcon::LOCK) + 4.0f : 0.0f;
		const float BadgeWidth = pBadge ? TextRender()->TextWidth(BADGE_SIZE, pBadge) + 10.0f + LockW : 0.0f;
		const float ButtonsWidth = 2.0f * ICON_SIZE + 4.0f + (Spec.m_pToggle != nullptr ? SWITCH_WIDTH + 8.0f : 0.0f);
		const float TitleWidth = TextRender()->TextWidth(TITLE_SIZE, pTitle);
		const float HeaderWidth = pColumn->w - INDENT * Spec.m_Indent - 2.0f * MARGIN - ButtonsWidth - CNullStyle::MARK_WIDTH - 7.0f;
		const bool BadgeBelow = pBadge && TitleWidth + 7.0f + BadgeWidth + (Locked ? 0.0f : 14.0f) > HeaderWidth;
		const bool HasBlurb = Spec.m_pBlurb && Spec.m_pBlurb[0] != '\0';
		float HeaderHeight = (HasBlurb ? CARD_HEADER : TITLE_SIZE) + (BadgeBelow ? 18.0f : 0.0f);
		if(HasBlurb && s_Page == PAGE_MISC)
		{
			float DescriptionHeight = 0.0f;
			TextRender()->TextWidth(BLURB_SIZE, Spec.m_pBlurb, -1, std::max(1.0f, HeaderWidth), 0,
				{.m_pHeight = &DescriptionHeight});
			HeaderHeight = TITLE_SIZE + TITLE_BLURB_GAP + std::max(BLURB_LINES * BLURB_SIZE, DescriptionHeight) +
				(BadgeBelow ? 18.0f : 0.0f) + 6.0f;
		}

		const float FullHeight = (HeaderHeight + 2.0f * MARGIN + (Shown > 0.001f ? MARGIN + Shown : 0.0f)) * Live;

		CUIRect Row;
		pColumn->HSplitTop(FullHeight, &Row, pColumn);
		pColumn->HSplitTop(MARGIN * Live, nullptr, pColumn);
		if(!s_ScrollRegion.AddRect(Row))
			return;

		// A block on its way out is drawn inside its own shrinking height, so the
		// heading is wiped away by the edge of the block rather than sliding over
		// whatever is underneath it. The clip takes the controls with it, so nothing
		// half gone can still be pressed.
		const bool Leaving = Live < 0.999f;
		if(Leaving)
			Ui()->ClipEnable(&Row);

		// The guide, then the block set in beside it - the same thing indentation
		// is in source. The line says these belong to the heading above them, so
		// the heading does not have to say it and nobody has to work it out.
		CUIRect Outer = Row;
		if(Spec.m_Indent > 0)
		{
			CUIRect Guide = Row;
			Guide.x += GUIDE_OFFSET;
			if(!Spec.m_Last)
				Guide.h += MARGIN;
			Style.Guide(Guide, 0.25f);
			Row.VSplitLeft(INDENT * Spec.m_Indent, nullptr, &Outer);
		}

		// The name is the control. The whole block while it is shut, which is a
		// target nobody can miss; the heading row once it is open, so reaching for
		// a slider cannot close the group the slider is in. Before the switch and
		// the icons, because the last claim on the pointer in a frame wins it and
		// those three sit inside this rect.
		CUIRect HitArea = Outer;
		if(pCard->m_Open)
			HitArea.h = HeaderHeight + 2.0f * MARGIN;
		// A locked card still lights up under the pointer - it is meant to be
		// noticed - but clicking it opens nothing.
		const bool Toggled = !Locked && Ui()->DoButtonLogic(pCard, 0, &HitArea, BUTTONFLAG_LEFT) != 0;

		const bool Hot = Ui()->HotItem() == pCard || Ui()->HotItem() == &pCard->m_Gear;
		Style.Surface(Outer, pCard->m_Open ? 0.10f : (Hot ? 0.13f : 0.07f));

		CUIRect Inner;
		Outer.Margin(MARGIN, &Inner);

		CUIRect Head, Buttons;
		Inner.HSplitTop(HeaderHeight, &Head, &Inner);
		Head.VSplitRight(ButtonsWidth, &Head, &Buttons);

		CUIRect Title, Blurb;
		Head.VSplitLeft(CNullStyle::MARK_WIDTH + 7.0f, nullptr, &Title);
		Title.HSplitTop(TITLE_SIZE, &Title, &Blurb);
		Blurb.HSplitTop(TITLE_BLURB_GAP, nullptr, &Blurb);
		if(BadgeBelow)
			Blurb.HSplitTop(18.0f, nullptr, &Blurb);

		CUIRect MarkRow = Title;
		MarkRow.x = Head.x;
		Style.Mark(MarkRow, pCard->m_Open || Hot ? 0.95f : 0.6f);

		// Dimmed while the feature is off, so a page of shut headings still says
		// which of them are doing anything without one being opened.
		const bool Dim = (Spec.m_pToggle != nullptr && !On) || Locked;
		SLabelProperties TitleProps;
		TitleProps.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, Dim ? 0.55f : (Hot ? 1.0f : 0.88f)));

		// The badge has its own space between the title and header controls.
		//
		// A fully sealed card wears an ELITE badge - the one thing worth shouting
		// there is what unlocks it. A card whose only its DRAWER is sealed does not:
		// the feature itself is owned (Never Die runs), it is only the tuning that is
		// Elite, so the header stays plain and the ELITE mark lives inside the drawer
		// instead. Gold for ELITE so it reads as a thing to want; orange for the
		// spec's own words (BETA and the like).
		// A locked card names the tier that unlocks it. The four crown-jewel bits are Elite;
		// everything else that can be locked is Plus (Free options are never locked, so they
		// never reach here). It used to say ELITE on every locked card, which was wrong for
		// the Plus features and read as "everything is Elite". An unlocked card keeps the
		// spec's own word (BETA and the like).
		CUIRect Chevron;
		Title.VSplitRight(Locked ? 0.0f : 14.0f, &Title, &Chevron);
		if(pBadge != nullptr)
		{
			CUIRect Badge = Title;
			Badge.w = BadgeWidth;
			Badge.h = 13.0f;
			if(BadgeBelow)
				Badge.y += TITLE_SIZE + 3.0f;
			else
			{
				Badge.x += TitleWidth + 7.0f;
				Badge.y += (TITLE_SIZE - Badge.h) / 2.0f;
				Title.w = TitleWidth;
			}

			// Gold for Elite (a thing to want), a cooler blue for Plus, orange for the spec's
			// own words. So the shop-window badge reads the right tier at a glance.
			const ColorRGBA BadgeColor = Elite ? ColorRGBA(1.0f, 0.80f, 0.20f, 0.90f) :
						     Locked ? ColorRGBA(0.42f, 0.70f, 1.0f, 0.90f) :
							      ColorRGBA(1.0f, 0.55f, 0.15f, 0.85f);
			Badge.Draw(BadgeColor, IGraphics::CORNER_ALL, 2.0f);
			SLabelProperties BadgeProps;
			BadgeProps.SetColor(ColorRGBA(0.08f, 0.05f, 0.0f, 1.0f));
			if(Locked)
			{
				CUIRect LockIcon, Word;
				Badge.VSplitLeft(LockW + 5.0f, &LockIcon, &Word);
				TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
				Ui()->DoLabel(&LockIcon, FontIcon::LOCK, BADGE_SIZE, TEXTALIGN_MC, BadgeProps);
				TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
				Ui()->DoLabel(&Word, pBadge, BADGE_SIZE, TEXTALIGN_MC, BadgeProps);
			}
			else
			{
				Ui()->DoLabel(&Badge, pBadge, BADGE_SIZE, TEXTALIGN_MC, BadgeProps);
			}
		}
		// Reserve badge and chevron space before fitting the translated title.
		Ui()->DoLabel(&Title, pTitle, TITLE_SIZE, TEXTALIGN_ML, TitleProps);

		if(!Locked)
		{
			SLabelProperties ChevronProps;
			ChevronProps.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, Hot ? 0.75f : 0.30f));
			ChevronProps.m_EnableWidthCheck = false;
			TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
			TextRender()->SetRenderFlags(ETextRenderFlags::TEXT_RENDER_FLAG_ONLY_ADVANCE_WIDTH | ETextRenderFlags::TEXT_RENDER_FLAG_NO_X_BEARING | ETextRenderFlags::TEXT_RENDER_FLAG_NO_Y_BEARING | ETextRenderFlags::TEXT_RENDER_FLAG_NO_OVERSIZE);
			Ui()->DoLabel(&Chevron, pCard->m_Open ? FontIcon::CHEVRON_UP : FontIcon::CHEVRON_DOWN, 9.0f, TEXTALIGN_ML, ChevronProps);
			TextRender()->SetRenderFlags(0);
			TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
		}

		if(HasBlurb)
		{
			SLabelProperties BlurbProps;
			BlurbProps.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.45f));
			BlurbProps.m_MaxWidth = Blurb.w;
			// Top-aligned so a wrapped second line grows downward into the room reserved for
			// it, rather than a centred block spilling above and below a single line.
			Ui()->DoLabel(&Blurb, Spec.m_pBlurb, BLURB_SIZE, TEXTALIGN_TL, BlurbProps);
		}

		// The switch, on the heading. This is the whole point of it being here: the
		// one setting a group is about is not one of the things inside the group,
		// and turning a feature on should never mean opening a drawer first.
		// A sealed card shows none of the working controls - no switch to flip, no
		// reset, no gear. There is nothing here to operate until it is bought, and
		// offering the controls anyway is the exact confusion this whole pass is
		// removing. The ELITE badge is the only thing in the header row that speaks.
		if(!Locked)
		{
			if(Spec.m_pToggle != nullptr)
			{
				CUIRect Track;
				Buttons.VSplitLeft(SWITCH_WIDTH, &Track, &Buttons);
				Buttons.VSplitLeft(8.0f, nullptr, &Buttons);
				Track.HSplitTop(ICON_SIZE, &Track, nullptr);
				Track.HMargin((Track.h - SWITCH_HEIGHT) / 2.0f, &Track);

				if(Ui()->DoButtonLogic(&pCard->m_Toggle, 0, &Track, BUTTONFLAG_LEFT))
					*Spec.m_pToggle ^= 1;
				Style.Switch(Track, On, pCard->m_Switch);
				if(const char *pHelp = Explain(Spec.m_pToggleName))
					Ui()->DoToolTip(&pCard->m_Toggle, &Track, pHelp, 260.0f);
			}

			CUIRect ResetIcon, GearIcon;
			Buttons.HSplitTop(ICON_SIZE, &Buttons, nullptr);
			Buttons.VSplitLeft(ICON_SIZE, &ResetIcon, &GearIcon);
			GearIcon.VSplitLeft(4.0f, nullptr, &GearIcon);

			// This block's own defaults, and nothing else's. The one in the banner
			// resets everything at once and asks first; this one is small, local and
			// obvious enough not to need a confirmation nobody would read.
			if(IconButton(&pCard->m_Reset, &ResetIcon, FontIcon::ARROW_ROTATE_LEFT, 0.45f,
				   Spec.m_pToggleName && str_comp(Spec.m_pToggleName, "null_godmode") == 0 ? Localize("Reset the selected Avoid mode") : Localize("Reset this group to its defaults")))
			{
				if(Spec.m_pToggleName && str_comp(Spec.m_pToggleName, "null_godmode") == 0)
					GameClient()->m_GodMode.m_AvoidModes.ResetMode();
				else for(const char *pName : Settings)
					if(!GameClient()->m_GodMode.m_AvoidModes.ResetField(pName)) ConfigManager()->Reset(pName);
			}

			// No drawer on a plain block, and no way to shut one by accident either.
			//
			// A gear on a heading is a promise that there is something behind it. Put
			// it on a list of four switches and the promise is false twice over:
			// nothing is hidden, and the heading now looks like a feature that can be
			// turned on - so a box called "Other" reads as a thing rather than as the
			// place the leftovers live.
			if(!Spec.m_Plain)
			{
				if(IconButton(&pCard->m_Gear, &GearIcon, FontIcon::GEAR, pCard->m_Open ? 0.95f : 0.5f,
					   pCard->m_Open ? Localize("Collapse this group") : Localize("Expand this group")))
					pCard->m_Open = !pCard->m_Open;

				if(Toggled)
					pCard->m_Open = !pCard->m_Open;
			}
		}

		if(Shown <= 0.001f)
		{
			if(Leaving)
				Ui()->ClipDisable();
			return;
		}

		// Clipped to the block, so a half open one shows a half drawn list sliding
		// out from under its own heading instead of spilling over the next. The
		// clip takes the controls out of reach as well, so nothing can be pressed
		// on its way past.
		Inner.HSplitTop(MARGIN, nullptr, &Inner);

		// Clipped to what the content is actually allotted, not to the whole block.
		//
		// The block keeps a margin under the content, and that margin is inside the
		// block - so a half open group drew the row it is meant to be hiding into it
		// and a sliver of the next slider showed under the buttons. The horizontal
		// freedom stays the block's, since scrollbar handles reach into it.
		CUIRect Clip = Outer;
		Clip.y = Inner.y;
		Clip.h = Inner.h;
		Ui()->ClipEnable(&Clip);
		// A locked drawer is drawn but frozen: the sliders and boxes show, so a Plus
		// user sees exactly what Elite tunes, but not one of them can be moved. This is
		// the "shown, not usable" the whole pass is for, at the row level.
		//
		// SetEnabled(false) alone does NOT hold: a control still claims the becoming-hot
		// slot during the disabled render (SetHotItem does not check Enabled), and once
		// Enabled is restored it is live and grabbable next frame. So the hot claim any
		// frozen control makes is captured and put back to what it was before the
		// drawer - a locked slider can never become hot, so it can never be dragged.
		const void *pHotBeforeDrawer = DrawerLocked ? Ui()->NextHotItem() : nullptr;
		if(DrawerLocked)
			Ui()->SetEnabled(false);
		RenderContent(Inner);
		if(DrawerLocked)
		{
			Ui()->SetEnabled(true);
			Ui()->SetHotItem(pHotBeforeDrawer);
			// A faint scrim over the frozen rows, with one big gold lock in the
			// middle of them, so it reads as sealed at a glance without a word on the
			// header. The feature is owned; only these numbers are Elite.
			Clip.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.40f), IGraphics::CORNER_NONE, 0.0f);
			const float LockSize = std::clamp(Clip.h * 0.5f, 18.0f, 44.0f);
			SLabelProperties LockProps;
			LockProps.SetColor(ColorRGBA(1.0f, 0.80f, 0.20f, 0.90f));
			TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
			Ui()->DoLabel(&Clip, FontIcon::LOCK, LockSize, TEXTALIGN_MC, LockProps);
			TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
		}
		Ui()->ClipDisable();
		if(Leaving)
			Ui()->ClipDisable();
	};

	// The page decides its own shape, because the pages are not the same shape.
	const int Layout = (s_Page == PAGE_MISC || s_Page == PAGE_VISION ||
				   s_Page == PAGE_SURVIVAL || s_Page == PAGE_COMBAT || s_Page == PAGE_BINDS) ?
				  LAYOUT_DOUBLE :
				  LAYOUT_SINGLE;

	CUIRect Column, Left, Right;
	if(Layout == LAYOUT_DOUBLE)
	{
		CUIRect Both;
		MainView.VMargin(std::max(0.0f, (MainView.w - DOUBLE_WIDTH) / 2.0f), &Both);
		Both.VSplitMid(&Left, &Right, MARGIN);
		Column = Left;
	}
	else
	{
		MainView.VMargin(std::max(0.0f, (MainView.w - COLUMN_WIDTH) / 2.0f), &Column);
		Left = Column;
	}

	// Families alternate left, right, left, ... by their order on the page, and NOT by
	// which column is currently shorter.
	//
	// The shorter-column rule balanced the two ends, but it read the live fill height
	// to do it - so opening or closing one card changed a height, which changed which
	// column was shorter, which sent the NEXT card to the other side. Cards jumped
	// between columns as you toggled things, which is exactly the "they keep moving
	// left and right" complaint. A fixed parity is stable: a card's column is decided
	// by its position in the list and nothing it or its neighbours do afterwards moves
	// it. The two ends can sit at slightly different heights; that is the price of not
	// having the page rearrange itself under the cursor, and it is worth paying.
	//
	// A FAMILY, not a block: an indented child means "inside the thing above it", so a
	// parent picks the side and everything indented under it follows to the same side
	// until the next parent comes along.
	CUIRect *pFamily = &Column;
	int FamilyIndex = 0;
	const auto Place = [&](int Indent = 0) -> CUIRect * {
		if(Layout == LAYOUT_SINGLE)
			return &Column;
		if(Indent == 0)
			pFamily = (FamilyIndex++ % 2 == 0) ? &Left : &Right;
		return pFamily;
	};

	static CCard s_NeverDie, s_Dummy, s_LetGo, s_Ground, s_Force, s_Chooses, s_Deep, s_Spend;
	static CCard s_Incoming, s_HammerDodge, s_AvoidRocket, s_Knockback, s_HookCounter, s_AnchorHook, s_DummyLaserUnfreeze, s_Serial, s_SerialDummy, s_Answer, s_Autopsy;
	static CCard s_AutoHammer, s_AutoGrenade, s_QuickStop, s_CounterHammer, s_HookFlicker, s_Juke, s_HookCling;
	static CCard s_Fly, s_Routing, s_FlyWorld;
	// Misc families have fixed semantic columns, independent of open drawer height.
	const auto MiscPlace = [&](bool RightSide) -> CUIRect * {
		return Layout == LAYOUT_SINGLE ? &Column : (RightSide ? &Right : &Left);
	};
	static CCard s_Bots, s_Protections, s_Version, s_Identity, s_ModDetector, s_FakeAim, s_Other;
	static CCard s_Path, s_Markers, s_Colors, s_AimLines, s_BulletLines, s_StatusHud;
	static CCard s_Aimbot;
	static CCard s_Readouts, s_Ring, s_Budget, s_Ads, s_RescueVisuals;
	static CCard s_Profiles;

	switch(s_Page)
	{
	case PAGE_SURVIVAL:
	{
		GameClient()->m_GodMode.m_AvoidModes.Sync();
		const bool LegitAvoid = g_Config.m_NullAvoidMode == CNullAvoidModes::LEGIT;
		const bool AdvancedAvoid = !LegitAvoid && g_Config.m_NullAvoidAdvanced && GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_NEVERDIE_TUNE);
		// Keep the two avoid families left; other survival cards belong on the right.
		CUIRect *pLeft = Layout == LAYOUT_DOUBLE ? &Left : &Column;
		CUIRect *pRight = Layout == LAYOUT_DOUBLE ? &Right : &Column;
		Card(pLeft, {.m_pCard = &s_NeverDie, .m_pTitle = Localize("Avoid Freeze"),
				      .m_pBlurb = Localize("Choose how Avoid protects you."),
				      .m_pToggle = &g_Config.m_NullGodMode,
				      .m_pToggleName = "null_godmode",
				      .m_Feature = CNullAuth::FEATURE_NEVERDIE},
			Lines(4 + (AdvancedAvoid ? 6 : 0)),
			{"null_godmode", "null_godmode_react", "null_godmode_hysteresis", "null_godmode_horizon",
				"null_godmode_last_moment", "null_godmode_grace", "null_godmode_freeze_cost"},
			[&](CUIRect View) {
				Choice(&View, &g_Config.m_NullAvoidMode, "null_avoid_mode", {"Legit Mode", "Boost", "Overdrive", "God"}, 0, CNullAuth::FEATURE_V4, -2);
				GameClient()->m_GodMode.m_AvoidModes.Sync();
				const char *pDescription = g_Config.m_NullAvoidMode == CNullAvoidModes::LEGIT ? Localize("Even I am not sure whether it protects you.") :
					g_Config.m_NullAvoidMode == CNullAvoidModes::BOOST ? Localize("Very relaxed, but sometimes it roleplays being blind.") :
					g_Config.m_NullAvoidMode == CNullAvoidModes::OVERDRIVE ? Localize("The least interference for the protection it provides.") :
					Localize("It may intervene in some situations, but provides the strongest protection.");
				CUIRect Description;
				View.HSplitTop(Lines(2), &Description, &View);
				Ui()->DoLabel(&Description, pDescription, 11.0f, TEXTALIGN_ML, {.m_MaxWidth = Description.w});
				if(g_Config.m_NullAvoidMode == CNullAvoidModes::LEGIT)
					CheckBox(&View, &g_Config.m_NullAvoidLegitHook, "null_avoid_legit_hook", Localize("Protect me from my own hooks too"));
				else
					CheckBox(&View, &g_Config.m_NullAvoidAdvanced, "null_avoid_advanced", "Advanced Mode", CNullAuth::FEATURE_NEVERDIE_TUNE);
				if(AdvancedAvoid && g_Config.m_NullAvoidMode != CNullAvoidModes::LEGIT)
				{
				Slider(&View, &g_Config.m_NullGodModeReact, "null_godmode_react", Localize("Activate when danger is within"), 1, 200, Localize(" ticks"));
				Slider(&View, &g_Config.m_NullGodModeHysteresis, "null_godmode_hysteresis", Localize("Return control once safer by"), 0, 200, Localize(" ticks"));
				Slider(&View, &g_Config.m_NullGodModeHorizon, "null_godmode_horizon", Localize("Watch your input for"), 5, 200, Localize(" ticks"));
				CheckBox(&View, &g_Config.m_NullGodModeLastMoment, "null_godmode_last_moment", Localize("Wait for the last tick that can save you"));
				Slider(&View, &g_Config.m_NullGodModeGrace, "null_godmode_grace", Localize("Minimum safety margin"), 1, 40, Localize(" ticks"));
				Slider(&View, &g_Config.m_NullGodModeFreezeCost, "null_godmode_freeze_cost", Localize("Penalty per frozen tick"), 0, 100000, "");
				}
			});

		// Advanced settings belong to the selected non-Legit bank.
		// Everything below belongs to it. Always visited, never gated on the
		// parent's animation: a gate deletes the child outright, which is exactly
		// the frame the child needed in order to fold away itself.
		if(AdvancedAvoid)
		{
			Card(pLeft, {.m_pCard = &s_LetGo, .m_pTitle = Localize("Hook release"),
					      .m_pBlurb = Localize("Releases a hook that is dragging you into danger."),
					      .m_Indent = 1, .m_pToggle = &g_Config.m_NullGodModeLetGo, .m_pToggleName = "null_godmode_let_go",
					      .m_Feature = CNullAuth::FEATURE_NEVERDIE_TUNE},
				Lines(2), {"null_godmode_let_go", "null_godmode_cut_hold", "null_godmode_cut_window"},
				[&](CUIRect View) {
					Slider(&View, &g_Config.m_NullGodModeCutHold, "null_godmode_cut_hold", Localize("Hold the release for"), 0, 40, Localize(" ticks"));
					Slider(&View, &g_Config.m_NullGodModeCutWindow, "null_godmode_cut_window", Localize("Evaluate a release over"), 0, 200, Localize(" ticks"));
				});

			Card(pLeft, {.m_pCard = &s_Ground, .m_pTitle = Localize("Position hold"),
					      .m_pBlurb = Localize("The spot it defends, and how far you can carry it with you."),
					      .m_Indent = 1, .m_Feature = CNullAuth::FEATURE_NEVERDIE_TUNE},
				Lines(4),
				{"null_godmode_hold", "null_godmode_hold_slack", "null_godmode_anchor_speed", "null_godmode_anchor_leash"},
				[&](CUIRect View) {
					Slider(&View, &g_Config.m_NullGodModeHold, "null_godmode_hold", Localize("Hold position"), 0, 200, "%");
					Slider(&View, &g_Config.m_NullGodModeHoldSlack, "null_godmode_hold_slack", Localize("Allowed drift radius"), 0, 400, "");
					Slider(&View, &g_Config.m_NullGodModeAnchorSpeed, "null_godmode_anchor_speed", Localize("Your keys move it at"), 0, 4000, "");
					Slider(&View, &g_Config.m_NullGodModeAnchorLeash, "null_godmode_anchor_leash", Localize("Maximum lead distance"), 16, 1000, "");
				});

			Card(pLeft, {.m_pCard = &s_Force, .m_pTitle = Localize("Reflexes"),
					      .m_pBlurb = Localize("How much earlier it reacts when something affects you."),
					      .m_Indent = 1, .m_Feature = CNullAuth::FEATURE_NEVERDIE_TUNE},
				Lines(6),
				{"null_godmode_react_speed", "null_godmode_react_shock",
					"null_godmode_react_hooked", "null_godmode_antiknockback", "null_godmode_veto_ticks",
					"null_godmode_veto_fire"},
				[&](CUIRect View) {
					Slider(&View, &g_Config.m_NullGodModeReactSpeed, "null_godmode_react_speed", Localize("React earlier at high speed"), 0, 400, "%");
					// null_godmode_react_speed_fast: removed from the menu - now server-controlled (Layer 6).
					Slider(&View, &g_Config.m_NullGodModeReactShock, "null_godmode_react_shock", Localize("React earlier when hit"), 0, 400, "%");
					Slider(&View, &g_Config.m_NullGodModeReactHooked, "null_godmode_react_hooked", Localize("React earlier while hooked"), 0, 100, Localize(" ticks"));
					Slider(&View, &g_Config.m_NullGodModeAntiKnockback, "null_godmode_antiknockback", Localize("Resist being dragged"), 100, 2000, "%");
					Slider(&View, &g_Config.m_NullGodModeVetoTicks, "null_godmode_veto_ticks", Localize("Refuse a step off the edge within"), 0, 20, Localize(" ticks"));
					// null_godmode_veto_hook: removed from the menu - now server-controlled (Layer 6).
					Slider(&View, &g_Config.m_NullGodModeVetoFire, "null_godmode_veto_fire", Localize("Check your own grenade before firing, within"), 0, 60, Localize(" ticks"));
				});

			Card(pLeft, {.m_pCard = &s_Chooses, .m_pTitle = Localize("Decision making"),
					      .m_pBlurb = Localize("How far ahead a rescue is judged, and how much your input counts."),
					      .m_Indent = 1, .m_Feature = CNullAuth::FEATURE_NEVERDIE_TUNE},
				Lines(8),
				{"null_godmode_plan_horizon", "null_godmode_follow", "null_godmode_deviation", "null_godmode_continuity",
					"null_godmode_settle", "null_godmode_travel", "null_godmode_coast",
					"null_godmode_hand_back"},
				[&](CUIRect View) {
					Slider(&View, &g_Config.m_NullGodModePlanHorizon, "null_godmode_plan_horizon", Localize("Plan a rescue over"), 2, 60, Localize(" ticks"));
					Slider(&View, &g_Config.m_NullGodModeFollow, "null_godmode_follow", Localize("Follow a rescue before re-planning for"), 0, 40, Localize(" ticks"));
					Slider(&View, &g_Config.m_NullGodModeDeviation, "null_godmode_deviation", Localize("Respect for your input"), 0, 5000, "");
					Slider(&View, &g_Config.m_NullGodModeContinuity, "null_godmode_continuity", Localize("Penalty for changing its decision"), 0, 2000, "");
					Slider(&View, &g_Config.m_NullGodModeSettle, "null_godmode_settle", Localize("Penalty for ending a rescue at speed"), 0, 2000, "");
					Slider(&View, &g_Config.m_NullGodModeTravel, "null_godmode_travel", Localize("Penalty for being saved elsewhere"), 0, 5000, "");
					Slider(&View, &g_Config.m_NullGodModeCoast, "null_godmode_coast", Localize("Coast on after a rescue for"), 0, 60, Localize(" ticks"));
					// null_godmode_hazard_speed: removed from the menu - now server-controlled (Layer 6).
					CheckBox(&View, &g_Config.m_NullGodModeHandBack, "null_godmode_hand_back", Localize("Reward returning control to you"));
				});

			// A tuning of how HARD it searches, never how it acts, so it can only find a
			// better escape - badged VERY HIGH CPU because it fans a much larger search
			// across the cores and is meant for a strong machine.
			Card(pLeft, {.m_pCard = &s_Deep, .m_pTitle = Localize("Fight harder in crowds"),
					      .m_pBlurb = Localize("Searches deeper and further for an escape when surrounded."),
					      .m_Indent = 1, .m_pToggle = &g_Config.m_NullGodModeDeep, .m_pToggleName = "null_godmode_deep",
					      .m_pBadge = "VERY HIGH CPU", .m_Feature = CNullAuth::FEATURE_NEVERDIE_TUNE},
				Lines(2), {"null_godmode_deep", "null_godmode_deep_horizon", "null_godmode_deep_chain"},
				[&](CUIRect View) {
					Slider(&View, &g_Config.m_NullGodModeDeepHorizon, "null_godmode_deep_horizon", Localize("Simulate a rescue over"), 10, 60, Localize(" ticks"));
					Slider(&View, &g_Config.m_NullGodModeDeepChain, "null_godmode_deep_chain", Localize("Search one move deeper from the best option"), 0, 12, "");
				});

			Card(pLeft, {.m_pCard = &s_Spend, .m_pTitle = Localize("Action costs"),
					      .m_pBlurb = Localize("Relative cost of each move; a costly one can still be chosen."),
					      // Elite-only: Plus holds NEVERDIE_TUNE (so it may tune the rest of
					      // Never Die), but the spend options are carved out onto their own bit
					      // so Plus sees them locked while Elite gets them.
					      .m_Indent = 1, .m_Last = true, .m_Feature = CNullAuth::FEATURE_NEVERDIE_SPEND},
				Lines(7),
				{"null_godmode_commitment", "null_godmode_hook_cost", "null_godmode_tee_hook_cost",
					"null_godmode_hook_age", "null_godmode_air_jump", "null_godmode_wall_cost",
					"null_godmode_chain"},
				[&](CUIRect View) {
					Slider(&View, &g_Config.m_NullGodModeCommitment, "null_godmode_commitment", Localize("Prefer the smallest action"), 0, 20000, "");
					Slider(&View, &g_Config.m_NullGodModeHookCost, "null_godmode_hook_cost", Localize("Prefer moving over hooking"), 0, 20000, "");
					Slider(&View, &g_Config.m_NullGodModeTeeHookCost, "null_godmode_tee_hook_cost", Localize("Avoid hooking players"), 0, 20000, "");
					Slider(&View, &g_Config.m_NullGodModeHookAge, "null_godmode_hook_age", Localize("Penalty for releasing a held hook"), 0, 2000, "");
					Slider(&View, &g_Config.m_NullGodModeAirJump, "null_godmode_air_jump", Localize("Penalty for using your air jump"), 0, 20000, "");
					Slider(&View, &g_Config.m_NullGodModeWallCost, "null_godmode_wall_cost", Localize("Avoid ending up against a wall"), 0, 2000, "");
					Slider(&View, &g_Config.m_NullGodModeChain, "null_godmode_chain", Localize("Search deeper when stuck, from"), 0, 12, "");
				});
		}

		// Dodging shots sits with survival, not combat: it is the same "do not die"
		// job as Never Die, just against shells in the air rather than the map.
		Card(pRight, {.m_pCard = &s_Incoming, .m_pTitle = Localize("Dodging shots"),
				      .m_pBlurb = Localize("Airborne shots are simulated, so dodging is precise."),
				      .m_pToggle = &g_Config.m_NullGodModeWeapons, .m_pToggleName = "null_godmode_weapons",
				      .m_Feature = CNullAuth::FEATURE_DODGING},
			Lines(1), {"null_godmode_weapons", "null_godmode_weapon_radius"},
			[&](CUIRect View) {
				Slider(&View, &g_Config.m_NullGodModeWeaponRadius, "null_godmode_weapon_radius", Localize("Watch for shots within"), 0, 6000, "");
			});

		// Its own feature, standing beside Never Die rather than under it: the same
		// engine pointed at the tee you are not steering, reusing every setting above.
		// Elite only, and badged HIGH CPU on purpose - two survival searches a tick is
		// a real cost, and the dummy is rougher than the tee you are actually driving.
			Card(pLeft, {.m_pCard = &s_Dummy, .m_pTitle = Localize("Dummy Avoid Freeze"),
				      .m_pBlurb = Localize("Runs survival on the tee you are not controlling, using your settings."),
				      .m_pToggle = &g_Config.m_NullGodModeDummy, .m_pToggleName = "null_godmode_dummy",
				      .m_pBadge = "BETA", .m_Feature = CNullAuth::FEATURE_DUMMY},
			Lines(3), {"null_godmode_dummy"},
			[&](CUIRect View) {
				SLabelProperties Props;
				Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.55f));
				Props.m_MaxWidth = View.w;
				Ui()->DoLabel(&View, Localize("The tee you are not controlling keeps itself alive using everything above - the same detection, dodging and reflexes. Turn it off for the serial killer, which needs freedom to move."), BLURB_SIZE, TEXTALIGN_TL, Props);
			});
		static CCard s_GrenadeBoost;
		Card(pRight, {.m_pCard = &s_GrenadeBoost, .m_pTitle = Localize("Grenade boost"),
				      .m_pBlurb = Localize("Hold left or right. Boosts pause while hooked."),
				      .m_Feature = CNullAuth::FEATURE_DODGING},
			Lines(15), {"null_grenade_boost", "null_bind_grenade_boost", "null_boost_contacts", "null_boost_speed",
				"null_boost_auto", "null_boost_save", "null_boost_lite", "null_boost_crowd", "null_boost_radius",
				"null_boost_crowdms", "null_boost_hookms", "null_boost_hammerms"}, [&](CUIRect View) {
				const int PreviousMode = g_Config.m_NullGrenadeBoost;
				Choice(&View, &g_Config.m_NullGrenadeBoost, "null_grenade_boost",
					{Localize("Off"), Localize("Saves only"), Localize("Whenever safe")});
				if(PreviousMode && !g_Config.m_NullGrenadeBoost)
					g_Config.m_NullGrenadeBoostResume = PreviousMode;
				static CButtonContainer s_BoostReader, s_BoostClear;
				{
					CUIRect Row, Label, KeyReader;
					View.HSplitTop(LINE_SIZE, &Row, &View);
					View.HSplitTop(LINE_SPACING, nullptr, &View);
					Row.VSplitRight(90.0f, &Label, &KeyReader);
					Ui()->DoLabel(&Label, Localize("Toggle key"), 13.0f, TEXTALIGN_ML);
					const CBindSlot Current(g_Config.m_NullBindGrenadeBoost, KeyModifier::NONE);
					const auto Result = GameClient()->m_KeyBinder.DoKeyReader(&s_BoostReader, &s_BoostClear, &KeyReader, Current, false);
					if(!Result.m_Aborted && Result.m_Bind != Current)
						g_Config.m_NullBindGrenadeBoost = Result.m_Bind.m_Key;
				}
				const auto Hint = [&](const char *pText) {
					CUIRect Row;
					View.HSplitTop(LINE_SIZE, &Row, &View);
					View.HSplitTop(LINE_SPACING, nullptr, &View);
					Ui()->DoLabel(&Row, pText, BLURB_SIZE, TEXTALIGN_ML);
				};
				Hint(Localize("Push off"));
				Choice(&View, &g_Config.m_NullBoostContacts, "null_boost_contacts",
					{Localize("Surfaces"), Localize("+ Slow tees"), Localize("Any object")});
				Slider(&View, &g_Config.m_NullBoostSpeed, "null_boost_speed", Localize("Tee speed from"), 0, 30, "");
				Hint(Localize("Boost when your tee reaches this speed. 0 = from rest."));
				CheckBox(&View, &g_Config.m_NullBoostAuto, "null_boost_auto", Localize("Switch to grenades and back"));
				CheckBox(&View, &g_Config.m_NullBoostSave, "null_boost_save", Localize("Improve rescue angles"));
				CheckBox(&View, &g_Config.m_NullBoostLite, "null_boost_lite", Localize("Lightweight search (CPU)"));
				Hint(Localize("May miss boosts or give less speed."));
				Slider(&View, &g_Config.m_NullBoostCrowd, "null_boost_crowd", Localize("Crowd size"), 0, 10, "");
				Slider(&View, &g_Config.m_NullBoostRadius, "null_boost_radius", Localize("Radius (tiles)"), 1, 12, "");
				Slider(&View, &g_Config.m_NullBoostCrowdMs, "null_boost_crowdms", Localize("After crowd (ms)"), 0, 5000, "");
				Slider(&View, &g_Config.m_NullBoostHookMs, "null_boost_hookms", Localize("After hook (ms)"), 0, 5000, "");
				Slider(&View, &g_Config.m_NullBoostHammerMs, "null_boost_hammerms", Localize("After hit (ms)"), 0, 5000, "");
			});

		Card(pRight, {.m_pCard = &s_DummyLaserUnfreeze, .m_pTitle = Localize("Dummy laser auto unfreeze"),
			.m_pBlurb = Localize("Your dummy fires its laser to unfreeze you, including wall bounces."),
			.m_pToggle = &g_Config.m_NullDummyLaserUnfreeze, .m_pToggleName = "null_dummy_laser_unfreeze",
			.m_Feature = CNullAuth::FEATURE_DUMMY},
			Lines(2), {"null_dummy_laser_unfreeze"}, [&](CUIRect View) {
				SLabelProperties Props;
				Props.m_MaxWidth = View.w;
				Ui()->DoLabel(&View, Localize("Requires a laser dummy. Waits for you to leave freeze unless you are grounded."), BLURB_SIZE, TEXTALIGN_TL, Props);
			});
		Card(pRight, {.m_pCard = &s_HammerDodge, .m_pTitle = Localize("Avoid hammers"),
				      .m_pBlurb = Localize("Stays out of people's hammer range."),
				      .m_pToggle = &g_Config.m_NullGodModeHammerDodge, .m_pToggleName = "null_godmode_hammer_dodge",
				      .m_Peek = Lines(1), .m_Feature = CNullAuth::FEATURE_HAMMERRANGE},
			Lines(4) + LINE_SIZE, {"null_godmode_hammer_dodge", "null_godmode_hammer_dodge_mode",
				"null_godmode_hammer_lookahead", "null_godmode_hammer_cost", "null_godmode_hammer_ring"},
			[&](CUIRect View) {
				// "Only whoever is hooking you" (option 0) is the tighter, higher-tier pick; Free
				// sees it locked and is left with "Anyone holding a hammer".
				Choice(&View, &g_Config.m_NullGodModeHammerDodgeMode, "null_godmode_hammer_dodge_mode",
					{Localize("Only whoever is hooking you"), Localize("Anyone holding a hammer")}, 0,
					CNullAuth::FEATURE_HAMMER_HOLDER, 0);
				View.HSplitTop(LINE_SPACING, nullptr, &View);
				Slider(&View, &g_Config.m_NullGodModeHammerLookahead, "null_godmode_hammer_lookahead", Localize("Detect it from"), 0, 60, Localize(" ticks"));
				Slider(&View, &g_Config.m_NullGodModeHammerCost, "null_godmode_hammer_cost", Localize("How strongly it avoids that range"), 0, 20000, "");
				CheckBox(&View, &g_Config.m_NullGodModeHammerRing, "null_godmode_hammer_ring", Localize("Show the range"));
			});

		Card(pRight, {.m_pCard = &s_AvoidRocket, .m_pTitle = Localize("Avoid rockets"),
				      .m_pBlurb = Localize("Stays out of the range of people holding a rocket."),
				      .m_pToggle = &g_Config.m_NullGodModeAvoidRocket, .m_pToggleName = "null_godmode_avoid_rocket",
				      .m_Peek = Lines(1), .m_Feature = CNullAuth::FEATURE_V4},
			Lines(4) + LINE_SIZE, {"null_godmode_avoid_rocket", "null_godmode_avoid_rocket_mode",
				"null_godmode_avoid_rocket_lookahead", "null_godmode_avoid_rocket_cost", "null_godmode_avoid_rocket_ring"},
			[&](CUIRect View) {
				// "Only whoever is hooking you" (option 0) is the tighter, higher-tier pick; a
				// session without it sees it locked and is left with "Anyone holding a rocket".
				Choice(&View, &g_Config.m_NullGodModeAvoidRocketMode, "null_godmode_avoid_rocket_mode",
					{Localize("Only whoever is hooking you"), Localize("Anyone holding a rocket")}, 0,
					CNullAuth::FEATURE_HAMMER_HOLDER, 0);
				View.HSplitTop(LINE_SPACING, nullptr, &View);
				Slider(&View, &g_Config.m_NullGodModeAvoidRocketLookahead, "null_godmode_avoid_rocket_lookahead", Localize("Detect it from"), 0, 60, Localize(" ticks"));
				Slider(&View, &g_Config.m_NullGodModeAvoidRocketCost, "null_godmode_avoid_rocket_cost", Localize("How strongly it avoids that range"), 0, 20000, "");
				CheckBox(&View, &g_Config.m_NullGodModeAvoidRocketRing, "null_godmode_avoid_rocket_ring", Localize("Show the range"));
			});

		break;
	}

	case PAGE_COMBAT:
	{
		// Combat places its cards by hand rather than by the alternating rule, because the
		// arrangement here is deliberate: weapon defense and automated weapons on the left,
		// reflex and hold cards on the right, serial killer and its dummy together. pLeft and
		// pRight are the two columns (or the single column when the page is not split).
		CUIRect *pLeft = (Layout == LAYOUT_DOUBLE) ? &Left : &Column;
		CUIRect *pRight = (Layout == LAYOUT_DOUBLE) ? &Right : &Column;

		// Weapon defense sits top-left: it is the one that uses your own weapons, and it
		// reads first. Plus and up, including automatic weapon selection.
		Card(pLeft, {&s_Answer, Localize("Weapon defense"),
				      Localize("Uses your own weapons to get you out of trouble."),
				      0, nullptr, nullptr, false, 0.0f, true, nullptr, CNullAuth::FEATURE_DODGING},
			Lines(4), {"null_godmode_grenade", "null_godmode_hammer", "null_godmode_auto_weapon",
				"null_godmode_restore_weapon"},
			[&](CUIRect View) {
				CheckBox(&View, &g_Config.m_NullGodModeGrenade, "null_godmode_grenade", Localize("Fire your grenade to save yourself"));
				CheckBox(&View, &g_Config.m_NullGodModeHammer, "null_godmode_hammer", Localize("Hammer back at point-blank range"));
				CheckBox(&View, &g_Config.m_NullGodModeAutoWeapon, "null_godmode_auto_weapon", Localize("Switch to a better weapon to survive"), CNullAuth::FEATURE_DODGING);
				// Bound to the switch above: only offered while it is on, and reads as its child.
				if(g_Config.m_NullGodModeAutoWeapon)
				{
					CUIRect Sub;
					View.VSplitLeft(INDENT, nullptr, &Sub);
					CheckBox(&Sub, &g_Config.m_NullGodModeRestoreWeapon, "null_godmode_restore_weapon", Localize("Switch back to your weapon afterwards"), CNullAuth::FEATURE_DODGING);
					View.HSplitTop(LINE_SIZE + LINE_SPACING, nullptr, &View);
				}
			});

		Card(pLeft, {.m_pCard = &s_AutoHammer, .m_pTitle = Localize("Auto hammer"),
				      .m_pBlurb = Localize("With a hammer in hand, swing at whoever comes into its reach."),
				      .m_pToggle = &g_Config.m_NullAutoHammer, .m_pToggleName = "null_auto_hammer",
				      .m_Feature = CNullAuth::FEATURE_MISC},
			Lines(3) + 28.0f + LINE_SPACING, {"null_auto_hammer", "null_auto_hammer_range", "null_bind_auto_hammer"},
			[&](CUIRect View) {
				// How near a target must be before it swings. "Touch" only when they are
				// truly in hit range; "near"/"max" swing earlier so a fast mover is caught
				// as they cross in, at the cost of some swings that land on nobody.
				Choice(&View, &g_Config.m_NullAutoHammerRange, "null_auto_hammer_range",
					{Localize("Touch"), Localize("Near"), Localize("Max")});
				View.HSplitTop(LINE_SPACING, nullptr, &View);

				// The hold key, editable here as well as on the Binds page - the same
				// config, so a change in either place shows in the other. Bound, it swings
				// only while held and keeps the key's own job; unbound, it is always on.
				CUIRect KeyRow, KeyLabel, KeyReader;
				View.HSplitTop(LINE_SIZE, &KeyRow, &View);
				View.HSplitTop(LINE_SPACING, nullptr, &View);
				KeyRow.VSplitRight(90.0f, &KeyLabel, &KeyReader);
				SLabelProperties KeyProps;
				KeyProps.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.9f));
				Ui()->DoLabel(&KeyLabel, Localize("Hold key"), 13.0f, TEXTALIGN_ML, KeyProps);
				static CButtonContainer s_HammerReader, s_HammerClear;
				const CBindSlot HammerCur(g_Config.m_NullBindAutoHammer, KeyModifier::NONE);
				const CKeyBinder::CKeyReaderResult HammerRes =
					GameClient()->m_KeyBinder.DoKeyReader(&s_HammerReader, &s_HammerClear, &KeyReader, HammerCur, false);
				if(!HammerRes.m_Aborted && !(HammerRes.m_Bind == HammerCur))
					g_Config.m_NullBindAutoHammer = HammerRes.m_Bind.m_Key;

				SLabelProperties Props;
				Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.55f));
				Props.m_MaxWidth = View.w;
				Ui()->DoLabel(&View, Localize("With no key bound it swings whenever a hammer is in hand. The key keeps its own job - hold mouse1 and it both fires and hammers."), BLURB_SIZE, TEXTALIGN_TL, Props);
			});

		Card(pLeft, {.m_pCard = &s_AutoGrenade, .m_pTitle = Localize("Auto grenade"),
				      .m_pBlurb = Localize("With a grenade in hand, blast back whoever hammers you."),
				      .m_pToggle = &g_Config.m_NullAutoGrenade, .m_pToggleName = "null_auto_grenade",
				      .m_Feature = CNullAuth::FEATURE_AUTOGRENADE},
			Lines(5) + 28.0f + 3.0f * LINE_SPACING, {"null_auto_grenade", "null_auto_grenade_range", "null_auto_grenade_delay", "null_auto_grenade_shock", "null_auto_grenade_safe", "null_bind_auto_grenade"},
			[&](CUIRect View) {
				// The hammerer must be within this range; the delay times the answer after the hit;
				// the shock threshold decides how hard a knock counts as a hammer hit.
				Slider(&View, &g_Config.m_NullAutoGrenadeRange, "null_auto_grenade_range", Localize("Answer a hammerer within"), 1, 40, Localize(" tiles"));
				Slider(&View, &g_Config.m_NullAutoGrenadeDelay, "null_auto_grenade_delay", Localize("Throw this long after the hit"), 0, 50, Localize(" ticks"));
				Slider(&View, &g_Config.m_NullAutoGrenadeShock, "null_auto_grenade_shock", Localize("Count a hit at a knock of"), 1, 40, "");
				CheckBox(&View, &g_Config.m_NullAutoGrenadeSafe, "null_auto_grenade_safe", Localize("Never fire when the blast would kill or freeze you"));
				View.HSplitTop(LINE_SPACING, nullptr, &View);

				// The hold key, same overlay as auto hammer: bound, it acts only while held and
				// keeps the key's own job; unbound, it is always on while the setting is.
				CUIRect KeyRow, KeyLabel, KeyReader;
				View.HSplitTop(LINE_SIZE, &KeyRow, &View);
				View.HSplitTop(LINE_SPACING, nullptr, &View);
				KeyRow.VSplitRight(90.0f, &KeyLabel, &KeyReader);
				SLabelProperties KeyProps;
				KeyProps.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.9f));
				Ui()->DoLabel(&KeyLabel, Localize("Hold key"), 13.0f, TEXTALIGN_ML, KeyProps);
				static CButtonContainer s_GrenadeReader, s_GrenadeClear;
				const CBindSlot GrenadeCur(g_Config.m_NullBindAutoGrenade, KeyModifier::NONE);
				const CKeyBinder::CKeyReaderResult GrenadeRes =
					GameClient()->m_KeyBinder.DoKeyReader(&s_GrenadeReader, &s_GrenadeClear, &KeyReader, GrenadeCur, false);
				if(!GrenadeRes.m_Aborted && !(GrenadeRes.m_Bind == GrenadeCur))
					g_Config.m_NullBindAutoGrenade = GrenadeRes.m_Bind.m_Key;

				SLabelProperties Props;
				Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.55f));
				Props.m_MaxWidth = View.w;
				Ui()->DoLabel(&View, Localize("It only answers a real hammer hit - a hard knock from an enemy in reach who just swung - so a fall or a tee standing by never sets it off. The shell is aimed dead on them for the hardest possible throw, thrown the set number of ticks after the hit, and never fires over Avoid Freeze."), BLURB_SIZE, TEXTALIGN_TL, Props);
			});

		Card(pRight, {.m_pCard = &s_CounterHammer, .m_pTitle = Localize("Counter hammer"),
				      .m_pBlurb = Localize("With a hammer in hand, swing straight back at whoever hammers you."),
				      .m_pToggle = &g_Config.m_NullCounterHammer, .m_pToggleName = "null_counter_hammer",
				      .m_Feature = CNullAuth::FEATURE_V4},
			Lines(2) + LINE_SPACING, {"null_counter_hammer"},
			[&](CUIRect View) {
				SLabelProperties Props;
				Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.55f));
				Props.m_MaxWidth = View.w;
				Ui()->DoLabel(&View, Localize("It answers only a real hammer hit - an enemy in reach who just swung - and swings back the same tick. Always on while switched on, and only ever at whoever hit you. Never fires over Avoid Freeze."), BLURB_SIZE, TEXTALIGN_TL, Props);
			});

		Card(pRight, {.m_pCard = &s_HookFlicker, .m_pTitle = Localize("Hook flicker"),
				      .m_pBlurb = Localize("While hooking a person, drop and re-grab in tiny flicks to scramble an enemy bot."),
				      .m_pToggle = &g_Config.m_NullHookFlicker, .m_pToggleName = "null_hook_flicker",
				      .m_Feature = CNullAuth::FEATURE_PAID_HOOKS, .m_ComingSoon = !NULL_BUILD_V4_HOOK_ACTIONS},
			Lines(3), {"null_hook_flicker", "null_hook_flicker_delay"},
			[&](CUIRect View) {
				// How wide the gap between flicks is. Each flick's exact gap is still randomised
				// within the mode, so the timing never falls into a rhythm.
				Choice(&View, &g_Config.m_NullHookFlickerDelay, "null_hook_flicker_delay",
					{Localize("Slow"), Localize("Medium"), Localize("Fast")});
				View.HSplitTop(LINE_SPACING, nullptr, &View);

				SLabelProperties Props;
				Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.55f));
				Props.m_MaxWidth = View.w;
				Ui()->DoLabel(&View, Localize("Only ever lets go when it can grab the same person straight back - in reach, a clear line, nothing between - so the hook is never lost. Does nothing on a wall hook, and never over Avoid Freeze. Works with any hook."), BLURB_SIZE, TEXTALIGN_TL, Props);
			});

		Card(pRight, {.m_pCard = &s_Juke, .m_pTitle = Localize("Juke"),
				      .m_pBlurb = Localize("After a hook, twitch left and right in the air to throw off enemy prediction."),
				      .m_pToggle = &g_Config.m_NullJuke, .m_pToggleName = "null_juke",
				      .m_Feature = CNullAuth::FEATURE_PAID_HOOKS, .m_ComingSoon = !NULL_BUILD_V4_HOOK_ACTIONS},
			Lines(4) + LINE_SIZE, {"null_juke", "null_juke_mode", "null_juke_ticks"},
			[&](CUIRect View) {
				const bool HookCounterOwns = g_Config.m_NullGodModeHookCounter != 0;
				if(HookCounterOwns)
				{
					// Hook counter owns movement while an enemy holds us, so the while-hooked
					// triggers cannot be picked here - only "after a hook lets go" remains. The
					// runtime enforces the same, so a hand-edited mode still behaves this way.
					CUIRect Row;
					View.HSplitTop(LINE_SIZE, &Row, &View);
					View.HSplitTop(LINE_SPACING, nullptr, &View);
					SLabelProperties LockProps;
					LockProps.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.45f));
					Ui()->DoLabel(&Row, Localize("Trigger: only after a hook lets go"), 13.0f, TEXTALIGN_ML, LockProps);
				}
				else
				{
					Choice(&View, &g_Config.m_NullJukeMode, "null_juke_mode",
						{Localize("After a hook lets go"), Localize("While being hooked"), Localize("Both")});
					View.HSplitTop(LINE_SPACING, nullptr, &View);
				}
				Slider(&View, &g_Config.m_NullJukeTicks, "null_juke_ticks", Localize("After-hook juke lasts"), 2, 100, Localize(" ticks"));
				View.HSplitTop(LINE_SPACING, nullptr, &View);
				SLabelProperties Props;
				Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.55f));
				Props.m_MaxWidth = View.w;
				if(HookCounterOwns)
					Ui()->DoLabel(&View, Localize("Can't juke while hooked - the Hook counter steers your movement then and has priority. It runs only once you are freed. Never over Avoid Freeze, and only in the air."), BLURB_SIZE, TEXTALIGN_TL, Props);
				else
					Ui()->DoLabel(&View, Localize("Twitches you left and right at random in the air so a bot leading a hook or grenade misjudges where you go. Never over Avoid Freeze, and only in the air."), BLURB_SIZE, TEXTALIGN_TL, Props);
			});

		Card(pRight, {.m_pCard = &s_QuickStop, .m_pTitle = Localize("Quick stop"),
				      .m_pBlurb = Localize("Let go of the movement keys and stop dead instead of sliding."),
				      .m_pToggle = &g_Config.m_NullQuickStop, .m_pToggleName = "null_quick_stop",
				      .m_Feature = CNullAuth::FEATURE_V4},
			Lines(1), {"null_quick_stop", "null_quick_stop_ground"},
			[&](CUIRect View) {
				CheckBox(&View, &g_Config.m_NullQuickStopGround, "null_quick_stop_ground", Localize("Only on the ground, never in the air"));
			});

		Card(pLeft, {.m_pCard = &s_HookCling, .m_pTitle = Localize("Hook cling"),
				      .m_pBlurb = Localize("When you hook someone, glue yourself to a chosen side of them."),
				      .m_pToggle = &g_Config.m_NullHookCling, .m_pToggleName = "null_hook_cling",
				      .m_Peek = Lines(1), .m_Feature = CNullAuth::FEATURE_PAID_HOOKS, .m_ComingSoon = !NULL_BUILD_V4_HOOK_ACTIONS},
			Lines(4) + 3.0f * LINE_SIZE, {"null_hook_cling", "null_hook_cling_up", "null_hook_cling_down", "null_hook_cling_left", "null_hook_cling_right"},
			[&](CUIRect View) {
				// Which sides it may cling to. It commits to whichever enabled side is nearest where
				// you threw the hook from, then holds you there. Top and bottom are on by default.
				CheckBox(&View, &g_Config.m_NullHookClingUp, "null_hook_cling_up", Localize("Top"));
				CheckBox(&View, &g_Config.m_NullHookClingDown, "null_hook_cling_down", Localize("Bottom"));
				CheckBox(&View, &g_Config.m_NullHookClingLeft, "null_hook_cling_left", Localize("Left"));
				CheckBox(&View, &g_Config.m_NullHookClingRight, "null_hook_cling_right", Localize("Right"));
				View.HSplitTop(LINE_SPACING, nullptr, &View);
				SLabelProperties Props;
				Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.55f));
				Props.m_MaxWidth = View.w;
				Ui()->DoLabel(&View, Localize("The offensive twin of Hook counter: while your rope is in someone it steers you onto the enabled side nearest where you hooked from and holds you there. Never over Avoid Freeze."), BLURB_SIZE, TEXTALIGN_TL, Props);
			});

		Card(pRight, {.m_pCard = &s_Knockback, .m_pTitle = Localize("Position hold"),
				      .m_pBlurb = Localize("Stops someone from moving you against your will."),
				      .m_pToggle = &g_Config.m_NullGodModeKnockback, .m_pToggleName = "null_godmode_knockback",
				      .m_Peek = Lines(1), .m_Feature = CNullAuth::FEATURE_HOLDING},
			Lines(4) + LINE_SIZE, {"null_godmode_knockback", "null_godmode_knockback_mode",
				"null_godmode_knockback_grip", "null_godmode_knockback_hold",
				"null_godmode_knockback_clearance"},
			[&](CUIRect View) {
				// The choice first, because it is what the feature IS. The numbers under
				// it describe how hard and for how long, which is a question you only
				// have after you have answered the first one.
				Choice(&View, &g_Config.m_NullGodModeKnockbackMode, "null_godmode_knockback_mode",
					{Localize("Only when idle"), Localize("Also during a fight")});
				View.HSplitTop(LINE_SPACING, nullptr, &View);
				Slider(&View, &g_Config.m_NullGodModeKnockbackGrip, "null_godmode_knockback_grip", Localize("How strongly it pulls you back"), 0, 2000, "%");
				Slider(&View, &g_Config.m_NullGodModeKnockbackHold, "null_godmode_knockback_hold", Localize("Keep trying to return for"), 1, 300, Localize(" ticks"));
				Slider(&View, &g_Config.m_NullGodModeKnockbackClearance, "null_godmode_knockback_clearance", Localize("Keep the return path clear of freeze by"), 0, 300, "");
			});

		Card(pRight, {.m_pCard = &s_HookCounter, .m_pTitle = Localize("Hook counter"),
				      .m_pBlurb = Localize("When hooked, moves you above or below the puller so they can't fling you."),
				      .m_pToggle = &g_Config.m_NullGodModeHookCounter, .m_pToggleName = "null_godmode_hook_counter",
				      .m_Feature = CNullAuth::FEATURE_SERIAL},
			Lines(3), {"null_godmode_hook_counter", "null_godmode_hook_counter_gap", "null_godmode_hook_counter_pull", "null_godmode_hook_counter_arc"},
			[&](CUIRect View) {
				Slider(&View, &g_Config.m_NullGodModeHookCounterGap, "null_godmode_hook_counter_gap", Localize("Aim past them by"), 16, 400, "");
				Slider(&View, &g_Config.m_NullGodModeHookCounterPull, "null_godmode_hook_counter_pull", Localize("How strongly it aims for that spot"), 0, 300, "%");
				Slider(&View, &g_Config.m_NullGodModeHookCounterArc, "null_godmode_hook_counter_arc", Localize("Swing around them (pendulum)"), 0, 100, "%");
			});

		Card(pRight, {.m_pCard = &s_AnchorHook, .m_pTitle = Localize("Anchor hook"),
				      .m_pBlurb = Localize("When someone hooks you, hook the wall opposite them so they can't reel you in."),
				      .m_pToggle = &g_Config.m_NullAnchorHook, .m_pToggleName = "null_anchor_hook",
				      .m_Feature = CNullAuth::FEATURE_PAID_HOOKS, .m_ComingSoon = !NULL_BUILD_V4_HOOK_ACTIONS},
			Lines(3) + LINE_SIZE, {"null_anchor_hook", "null_anchor_hook_ticks", "null_anchor_hook_rehook"},
			[&](CUIRect View) {
				Slider(&View, &g_Config.m_NullAnchorHookTicks, "null_anchor_hook_ticks", Localize("Hold the anchor for"), 2, 50, Localize(" ticks"));
				CheckBox(&View, &g_Config.m_NullAnchorHookRehook, "null_anchor_hook_rehook", Localize("Keep re-throwing it (endless brace/release cycle)"));
				View.HSplitTop(LINE_SPACING, nullptr, &View);
				SLabelProperties Props;
				Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.55f));
				Props.m_MaxWidth = View.w;
				Ui()->DoLabel(&View, Localize("When they hook you, throws your hook at the nearest wall opposite them and holds it for the chosen ticks, then releases - one anchor per grab. If they let go, so do you. Turn on re-throwing for the old endless brace/release cycle. Does nothing with no wall behind you, and never over Avoid Freeze."), BLURB_SIZE, TEXTALIGN_TL, Props);
			});

		Card(pLeft, {.m_pCard = &s_Serial, .m_pTitle = Localize("Serial killer"),
				      .m_pBlurb = Localize("Takes control to hunt. Never die keeps you alive while it works."),
				      .m_pToggle = &g_Config.m_NullSerialKiller,
				      .m_pToggleName = "null_serial_killer",
				      .m_pBadge = "BETA", .m_Feature = CNullAuth::FEATURE_SERIAL},
			Lines(18) + LINE_SIZE,
			{"null_serial_killer", "null_serial_pick", "null_serial_advance", "null_serial_range", "null_serial_lead", "null_serial_giveup",
				"null_serial_hook", "null_serial_hammer", "null_serial_grenade",
				"null_serial_wake_guard", "null_serial_shove", "null_serial_shove_range",
				"null_serial_haul", "null_serial_carry", "null_serial_safety", "null_serial_safe_range",
				"null_serial_press", "null_serial_foresight", "null_serial_foresight_range",
				"null_serial_ignore_friends", "null_serial_draw", "null_serial_path_interval"},
			[&](CUIRect View) {
				// Who it goes after, before anything about how. Everything below is a
				// question you only have once that is answered.
				Choice(&View, &g_Config.m_NullSerialPick, "null_serial_pick",
					{Localize("At crosshair"), Localize("Nearest"), Localize("War list"), Localize("Attack list")});
				View.HSplitTop(LINE_SPACING, nullptr, &View);
				CheckBox(&View, &g_Config.m_NullSerialAdvance, "null_serial_advance", Localize("Move on to the next target"));
				Slider(&View, &g_Config.m_NullSerialRange, "null_serial_range", Localize("Chase targets within"), 100, 4000, "");
				Slider(&View, &g_Config.m_NullSerialLead, "null_serial_lead", Localize("Lead the target by"), 0, 40, Localize(" ticks"));
				Slider(&View, &g_Config.m_NullSerialGiveUp, "null_serial_giveup", Localize("Give up after being stuck for"), 0, 500, Localize(" ticks"));
				CheckBox(&View, &g_Config.m_NullSerialHook, "null_serial_hook", Localize("Hold them with the hook"));
				CheckBox(&View, &g_Config.m_NullSerialHammer, "null_serial_hammer", Localize("Hammer at point-blank range"));
				CheckBox(&View, &g_Config.m_NullSerialGrenade, "null_serial_grenade", Localize("Use the grenade in between"));
				CheckBox(&View, &g_Config.m_NullSerialWakeGuard, "null_serial_wake_guard", Localize("Never hammer a frozen player"));
				CheckBox(&View, &g_Config.m_NullSerialShove, "null_serial_shove", Localize("Push them toward the freeze"));
				Slider(&View, &g_Config.m_NullSerialHaul, "null_serial_haul", Localize("Prefer dragging over hitting by"), 0, 1000, "");
				// Directly under hauling, because it is the same verb: this is how far
				// it is willing to haul once the hauling has become the whole job.
				Slider(&View, &g_Config.m_NullSerialCarry, "null_serial_carry", Localize("Carry a frozen player up to"), 0, 3000, "");
				Slider(&View, &g_Config.m_NullSerialSafety, "null_serial_safety", Localize("Value its own footing by"), 0, 1000, "");
				// How close it fights and what it refuses to stand in front of are one
				// question asked twice, so they sit together and directly under the
				// footing weight they trade against.
				Slider(&View, &g_Config.m_NullSerialPress, "null_serial_press", Localize("Value being right on top of them by"), 0, 1000, "");
				Slider(&View, &g_Config.m_NullSerialForesight, "null_serial_foresight", Localize("Value their possible retaliation by"), 0, 2000, "");
				Slider(&View, &g_Config.m_NullSerialForesightRange, "null_serial_foresight_range", Localize("Count targets within"), 0, 2000, "");
				CheckBox(&View, &g_Config.m_NullSerialIgnoreFriends, "null_serial_ignore_friends", Localize("Never target a friend"));
				CheckBox(&View, &g_Config.m_NullSerialDraw, "null_serial_draw", Localize("Highlight the target"));
			});

		// The same killer on the tee you are not steering, its own option and its own
		// toggle beside it. Elite only, badged HIGH CPU - a killer plus its survival on a
		// second tee is real work, and pair it with dummy Never Die or it walks itself
		// into the freeze it is driving somebody else into.
		// Directly under the serial killer in the same (left) column, the dummy killer it mirrors.
		Card(pLeft, {.m_pCard = &s_SerialDummy, .m_pTitle = Localize("Serial killer on the dummy"),
				      .m_pBlurb = Localize("Hunts on the tee you are not controlling, with its own target choice."),
				      .m_pToggle = &g_Config.m_NullSerialKillerDummy, .m_pToggleName = "null_serial_killer_dummy",
				      .m_pBadge = "BETA", .m_Feature = CNullAuth::FEATURE_DUMMY},
			Lines(6) + LINE_SIZE, {"null_serial_killer_dummy", "null_serial_pick_dummy", "null_serial_own"},
			[&](CUIRect View) {
				// The dummy chooses its own victim, and unlike the main killer it has no
				// crosshair - so the crosshair mode is gone and "same as main" takes its place,
				// pinning the dummy onto whoever the steered tee is hunting. Everything about how
				// it fights still follows the settings above.
				Choice(&View, &g_Config.m_NullSerialPickDummy, "null_serial_pick_dummy",
					{Localize("Nearest"), Localize("War list"), Localize("Attack list"), Localize("Same as main")});
				View.HSplitTop(LINE_SPACING, nullptr, &View);
				// Own-tee targeting lives here because this is the case that needs it: with
				// nobody else around, the only way to see the dummy kill is to let it kill you.
				CheckBox(&View, &g_Config.m_NullSerialOwn, "null_serial_own", Localize("Let the dummy hunt your own tee"));
				View.HSplitTop(LINE_SPACING, nullptr, &View);
				SLabelProperties Props;
				Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.55f));
				Props.m_MaxWidth = View.w;
				Ui()->DoLabel(&View, Localize("The tee you are not controlling picks its own target and works it using the weapons and footing above. Enable Never die for the dummy too, or it will die doing this."), BLURB_SIZE, TEXTALIGN_TL, Props);
			});

		break;
	}

	case PAGE_AIMBOT:
	{
		// A small heading, so a stretch of settings says what it is about rather than
		// running one group straight into the next - the whole page was a wall of rows.
		const auto SubHeading = [&](CUIRect *pView, const char *pText) {
			// A little air above it, so the heading reads as the start of a new group
			// rather than crowding the setting that ended the last one.
			pView->HSplitTop(6.0f, nullptr, pView);
			CUIRect Row;
			pView->HSplitTop(16.0f, &Row, pView);
			SLabelProperties P;
			P.SetColor(ColorRGBA(0.55f, 0.85f, 1.0f, 0.85f));
			Ui()->DoLabel(&Row, pText, BLURB_SIZE, TEXTALIGN_ML, P);
		};

		// Always expanded: its settings are the page, so there is no drawer to open and no
		// gear to open it - only the master on/off switch stays on the heading.
		Card(&Column, {.m_pCard = &s_Aimbot, .m_pTitle = Localize("Aimbot"),
				      .m_pBlurb = Localize("Aims at a target for you, without moving your crosshair."),
				      .m_pToggle = &g_Config.m_NullAimbot, .m_pToggleName = "null_aimbot",
				      .m_Plain = true},
			Lines(18) + 46.0f + LINE_SIZE,
			{"null_aimbot", "null_aimbot_weapon_sel", "null_ping_lead",
				"null_aimbot_hook", "null_aimbot_hammer", "null_aimbot_gun", "null_aimbot_shotgun",
				"null_aimbot_grenade", "null_aimbot_laser",
				"null_aimbot_knock_gun", "null_aimbot_knock_shotgun", "null_aimbot_knock_grenade",
				"null_aimbot_knock_laser", "null_aimbot_knock_range",
				"null_aimbot_fov_hook", "null_aimbot_fov_hammer", "null_aimbot_fov_gun",
				"null_aimbot_fov_shotgun", "null_aimbot_fov_grenade", "null_aimbot_fov_laser",
				"null_aimbot_priority_hook", "null_aimbot_priority_hammer", "null_aimbot_priority_gun",
				"null_aimbot_priority_shotgun", "null_aimbot_priority_grenade", "null_aimbot_priority_laser",
				"null_aimbot_draw_hook", "null_aimbot_draw_hammer", "null_aimbot_draw_gun",
				"null_aimbot_draw_shotgun", "null_aimbot_draw_grenade", "null_aimbot_draw_laser",
				"null_aimbot_alpha_hook", "null_aimbot_alpha_hammer", "null_aimbot_alpha_gun",
				"null_aimbot_alpha_shotgun", "null_aimbot_alpha_grenade", "null_aimbot_alpha_laser",
				"null_aimbot_sticky", "null_aimbot_sticky_margin", "null_aimbot_arc",
				"null_aimbot_line_of_sight", "null_aimbot_wallbounce", "null_aimbot_wallbounce_rays",
				"null_aimbot_ignore_friends", "null_aimbot_lead"},
			[&](CUIRect View) {
				// The one strip. Click a weapon to open its settings below; its icon is
				// green while its aim is on, underlined while it is the one being edited.
				WeaponStrip(&View);

				const int AimW = std::clamp((int)g_Config.m_NullAimbotWeaponSel, 0, 5);
				const char *apWeaponName[] = {Localize("Hook"), Localize("Hammer"), Localize("Pistol"),
					Localize("Shotgun"), Localize("Grenade"), Localize("Laser")};

				int *apOn[] = {&g_Config.m_NullAimbotHook, &g_Config.m_NullAimbotHammer, &g_Config.m_NullAimbotGun,
					&g_Config.m_NullAimbotShotgun, &g_Config.m_NullAimbotGrenade, &g_Config.m_NullAimbotLaser};
				const char *apOnName[] = {"null_aimbot_hook", "null_aimbot_hammer", "null_aimbot_gun",
					"null_aimbot_shotgun", "null_aimbot_grenade", "null_aimbot_laser"};
				const int aFeature[] = {0, 0, 0, CNullAuth::FEATURE_AIM_SHOTGUN,
					CNullAuth::FEATURE_AIM_BOMB, CNullAuth::FEATURE_AIM_LASER};
				int *apFov[] = {&g_Config.m_NullAimbotFovHook, &g_Config.m_NullAimbotFovHammer, &g_Config.m_NullAimbotFovGun,
					&g_Config.m_NullAimbotFovShotgun, &g_Config.m_NullAimbotFovGrenade, &g_Config.m_NullAimbotFovLaser};
				const char *apFovName[] = {"null_aimbot_fov_hook", "null_aimbot_fov_hammer", "null_aimbot_fov_gun",
					"null_aimbot_fov_shotgun", "null_aimbot_fov_grenade", "null_aimbot_fov_laser"};
				int *apPriority[] = {&g_Config.m_NullAimbotPriorityHook, &g_Config.m_NullAimbotPriorityHammer, &g_Config.m_NullAimbotPriorityGun,
					&g_Config.m_NullAimbotPriorityShotgun, &g_Config.m_NullAimbotPriorityGrenade, &g_Config.m_NullAimbotPriorityLaser};
				const char *apPriorityName[] = {"null_aimbot_priority_hook", "null_aimbot_priority_hammer", "null_aimbot_priority_gun",
					"null_aimbot_priority_shotgun", "null_aimbot_priority_grenade", "null_aimbot_priority_laser"};
				int *apDraw[] = {&g_Config.m_NullAimbotDrawHook, &g_Config.m_NullAimbotDrawHammer, &g_Config.m_NullAimbotDrawGun,
					&g_Config.m_NullAimbotDrawShotgun, &g_Config.m_NullAimbotDrawGrenade, &g_Config.m_NullAimbotDrawLaser};
				const char *apDrawName[] = {"null_aimbot_draw_hook", "null_aimbot_draw_hammer", "null_aimbot_draw_gun",
					"null_aimbot_draw_shotgun", "null_aimbot_draw_grenade", "null_aimbot_draw_laser"};
				int *apAlpha[] = {&g_Config.m_NullAimbotAlphaHook, &g_Config.m_NullAimbotAlphaHammer, &g_Config.m_NullAimbotAlphaGun,
					&g_Config.m_NullAimbotAlphaShotgun, &g_Config.m_NullAimbotAlphaGrenade, &g_Config.m_NullAimbotAlphaLaser};
				const char *apAlphaName[] = {"null_aimbot_alpha_hook", "null_aimbot_alpha_hammer", "null_aimbot_alpha_gun",
					"null_aimbot_alpha_shotgun", "null_aimbot_alpha_grenade", "null_aimbot_alpha_laser"};

				// ---- the selected weapon's own settings ----
				char aHead[64];
				str_format(aHead, sizeof(aHead), Localize("%s settings"), apWeaponName[AimW]);
				SubHeading(&View, aHead);

				// On/off first - it is what the green on the icon above reflects. Given a
				// little room beneath it so it reads as the switch for the whole group rather
				// than the first of a list.
				CheckBox(&View, apOn[AimW], apOnName[AimW], Localize("Aim this weapon"), aFeature[AimW]);
				View.HSplitTop(8.0f, nullptr, &View);
				// Field of view - which slice of the weapon's own reach you point into. There
				// is no distance slider: each weapon already reaches as far as it really does.
				Slider(&View, apFov[AimW], apFovName[AimW], Localize("Field of view"), 5, 360, "°");
				Choice(&View, apPriority[AimW], apPriorityName[AimW],
					{Localize("Nearest to crosshair"), Localize("Nearest to you")});
				View.HSplitTop(8.0f, nullptr, &View);

				// Max knockback, only on the weapons whose shot actually pushes.
				int *apKnock[] = {nullptr, nullptr, &g_Config.m_NullAimbotKnockGun,
					&g_Config.m_NullAimbotKnockShotgun, &g_Config.m_NullAimbotKnockGrenade, &g_Config.m_NullAimbotKnockLaser};
				const char *apKnockName[] = {"", "", "null_aimbot_knock_gun",
					"null_aimbot_knock_shotgun", "null_aimbot_knock_grenade", "null_aimbot_knock_laser"};
				if(apKnock[AimW] != nullptr)
				{
					CheckBox(&View, apKnock[AimW], apKnockName[AimW], Localize("Aim for maximum knockback"), CNullAuth::FEATURE_AIM_KNOCK);
					Slider(&View, &g_Config.m_NullAimbotKnockRange, "null_aimbot_knock_range", Localize("Only closer than"), 40, 800, "");
				}

				// ---- what is drawn on screen for this weapon ----
				SubHeading(&View, Localize("On-screen range ring"));
				Choice(&View, apDraw[AimW], apDrawName[AimW],
					{Localize("Don't show"), Localize("Always show"), Localize("Show only when held")});
				View.HSplitTop(LINE_SPACING, nullptr, &View);
				Slider(&View, apAlpha[AimW], apAlphaName[AimW], Localize("Ring opacity"), 5, 100, "%");

				// ---- settings shared by every weapon ----
				SubHeading(&View, Localize("Shared by all weapons"));
				CheckBox(&View, &g_Config.m_NullAimbotSticky, "null_aimbot_sticky", Localize("Stay on the current target"));
				Slider(&View, &g_Config.m_NullAimbotStickyMargin, "null_aimbot_sticky_margin", Localize("Switch only if another is better by"), 0, 90, "%");
				CheckBox(&View, &g_Config.m_NullAimbotLineOfSight, "null_aimbot_line_of_sight", Localize("Ignore targets behind a wall"));
				CheckBox(&View, &g_Config.m_NullAimbotLead, "null_aimbot_lead", Localize("Lead moving targets"));
				Slider(&View, &g_Config.m_NullPingLead, "null_ping_lead", Localize("Ping compensation (ticks)"), 0, 10, "");
				CheckBox(&View, &g_Config.m_NullAimbotArc, "null_aimbot_arc", Localize("Lob grenades over walls"));
				CheckBox(&View, &g_Config.m_NullAimbotWallbounce, "null_aimbot_wallbounce", Localize("Bounce lasers off walls"), CNullAuth::FEATURE_WALLBOUNCE);
				CheckBox(&View, &g_Config.m_NullAimbotIgnoreFriends, "null_aimbot_ignore_friends", Localize("Never target a friend"));
			});
		break;
	}

	case PAGE_VISION:
		Card(Place(), {&s_StatusHud, Localize("Status HUD"),
				      Localize("A corner panel showing which Null features are active."),
				      0, &g_Config.m_NullHud, "null_hud"},
			Lines(6),
			{"null_hud", "null_hud_size", "null_hud_pos", "null_hud_show_off"},
			[&](CUIRect View) {
				Slider(&View, &g_Config.m_NullHudSize, "null_hud_size", Localize("Size"), 30, 250, "%");
				Choice(&View, &g_Config.m_NullHudPos, "null_hud_pos",
					{Localize("Top left"), Localize("Top right"), Localize("Bottom left"), Localize("Bottom right"),
						Localize("Middle left"), Localize("Middle right")});
				View.HSplitTop(LINE_SPACING, nullptr, &View);
				// Two modes: active-only (adds and removes as you toggle) or the full list with marks.
				Choice(&View, &g_Config.m_NullHudShowOff, "null_hud_show_off",
					{Localize("Only active"), Localize("All, with marks")});
			});

		Card(Place(), {&s_AimLines, Localize("Aim lines"),
				      Localize("Shows where a shot would go before it is fired."),
				      0, &g_Config.m_NullAimLines, "null_aim_lines",
				      false, Lines(5)},
			Lines(7),
			{"null_aim_lines", "null_aim_line_self_only", "null_aim_line_gun", "null_aim_line_shotgun",
				"null_aim_line_grenade", "null_aim_line_laser", "null_aim_line_alpha", "null_aim_line_ticks"},
			[&](CUIRect View) {
				CheckBox(&View, &g_Config.m_NullAimLineSelfOnly, "null_aim_line_self_only", Localize("Only my own tee"));
				CheckBox(&View, &g_Config.m_NullAimLineGun, "null_aim_line_gun", Localize("Pistol"));
				CheckBox(&View, &g_Config.m_NullAimLineShotgun, "null_aim_line_shotgun", Localize("Shotgun"));
				CheckBox(&View, &g_Config.m_NullAimLineGrenade, "null_aim_line_grenade", Localize("Grenade"));
				CheckBox(&View, &g_Config.m_NullAimLineLaser, "null_aim_line_laser", Localize("Laser"));
				Slider(&View, &g_Config.m_NullAimLineAlpha, "null_aim_line_alpha", Localize("Opacity"), 5, 100, "%");
				Slider(&View, &g_Config.m_NullAimLineTicks, "null_aim_line_ticks", Localize("Trace a fired shot for"), 5, 200, Localize(" ticks"));
			});

		Card(Place(), {&s_BulletLines, Localize("Projectile lines"),
				      Localize("Traces projectiles already in the air."),
				      0, &g_Config.m_NullGodModeShotPath, "null_godmode_shot_path",
				      false, Lines(4)},
			Lines(6),
			{"null_godmode_shot_path", "null_bullet_line_self_only", "null_bullet_line_gun",
				"null_bullet_line_shotgun", "null_bullet_line_grenade", "null_bullet_line_alpha",
				"null_godmode_shot_path_ticks"},
			[&](CUIRect View) {
				CheckBox(&View, &g_Config.m_NullBulletLineSelfOnly, "null_bullet_line_self_only", Localize("Only my own projectiles"));
				CheckBox(&View, &g_Config.m_NullBulletLineGun, "null_bullet_line_gun", Localize("Projectile"));
				CheckBox(&View, &g_Config.m_NullBulletLineShotgun, "null_bullet_line_shotgun", Localize("Shotgun"));
				CheckBox(&View, &g_Config.m_NullBulletLineGrenade, "null_bullet_line_grenade", Localize("Grenade"));
				Slider(&View, &g_Config.m_NullBulletLineAlpha, "null_bullet_line_alpha", Localize("Opacity"), 5, 100, "%");
				Slider(&View, &g_Config.m_NullGodModeShotPathTicks, "null_godmode_shot_path_ticks", Localize("Trace a projectile for"), 5, 200, Localize(" ticks"));
			});

		Card(Place(), {&s_Path, Localize("Predicted path"),
				      Localize("Shows where you are really heading, using the real physics."),
				      0, &g_Config.m_NullPathLiner, "null_pathliner"},
			Lines(8),
			{"null_pathliner", "null_pathliner_ticks", "null_pathliner_width", "null_pathliner_opacity",
				"null_pathliner_taper", "null_pathliner_glow", "null_pathliner_flow",
				"null_pathliner_flow_speed", "null_pathliner_stop_on_freeze"},
			[&](CUIRect View) {
				Slider(&View, &g_Config.m_NullPathLinerTicks, "null_pathliner_ticks", Localize("Prediction length"), 5, 250, Localize(" ticks"));
				Slider(&View, &g_Config.m_NullPathLinerWidth, "null_pathliner_width", Localize("Line width"), 1, 20, "");
				Slider(&View, &g_Config.m_NullPathLinerOpacity, "null_pathliner_opacity", Localize("Opacity"), 5, 100, "%");
				CheckBox(&View, &g_Config.m_NullPathLinerTaper, "null_pathliner_taper", Localize("Fade out toward the far end"));
				CheckBox(&View, &g_Config.m_NullPathLinerGlow, "null_pathliner_glow", Localize("Glow"));
				CheckBox(&View, &g_Config.m_NullPathLinerFlow, "null_pathliner_flow", Localize("Moving light pulses"));
				Slider(&View, &g_Config.m_NullPathLinerFlowSpeed, "null_pathliner_flow_speed", Localize("Pulse speed"), 10, 400, "");
				CheckBox(&View, &g_Config.m_NullPathLinerStopOnFreeze, "null_pathliner_stop_on_freeze", Localize("Stop the path when frozen and still"));
			});

		{
			Card(Place(1), {&s_Markers, Localize("Markers"),
					      Localize("Key moments along the path worth highlighting."),
					      1, nullptr, nullptr, false, 0.0f, true},
				Lines(6),
				{"null_pathliner_freeze_marker", "null_pathliner_death_marker", "null_pathliner_end_marker",
					"null_pathliner_landing_marker", "null_pathliner_hook_marker", "null_pathliner_dummy"},
				[&](CUIRect View) {
					CheckBox(&View, &g_Config.m_NullPathLinerFreezeMarker, "null_pathliner_freeze_marker", Localize("Freeze entry point"));
					CheckBox(&View, &g_Config.m_NullPathLinerDeathMarker, "null_pathliner_death_marker", Localize("Kill tile hit"));
					CheckBox(&View, &g_Config.m_NullPathLinerEndMarker, "null_pathliner_end_marker", Localize("End of path"));
					CheckBox(&View, &g_Config.m_NullPathLinerLandingMarker, "null_pathliner_landing_marker", Localize("Ground contact"));
					CheckBox(&View, &g_Config.m_NullPathLinerHookMarker, "null_pathliner_hook_marker", Localize("Hook attach point"));
					CheckBox(&View, &g_Config.m_NullPathLinerDummy, "null_pathliner_dummy", Localize("Also show the dummy's path"));
				});

			Card(Place(1), {&s_Colors, Localize("Colors"),
					      Localize("The line under the logo previews this palette."),
					      1, nullptr, nullptr, true},
				4.0f * (COLOR_LINE_SIZE + COLOR_LINE_SPACING),
				{"null_pathliner_color_near", "null_pathliner_color_far",
					"null_pathliner_color_freeze", "null_pathliner_color_death"},
				[&](CUIRect View) {
					static CButtonContainer s_NearColor, s_FarColor, s_FreezeColor, s_DeathColor;
					DoLine_ColorPicker(&s_NearColor, COLOR_LINE_SIZE, COLOR_LABEL_SIZE, COLOR_LINE_SPACING, &View,
						Localize("Path color near the tee"), &g_Config.m_NullPathLinerColorNear,
						color_cast<ColorRGBA>(ColorHSLA(DefaultConfig::NullPathLinerColorNear)), false);
					DoLine_ColorPicker(&s_FarColor, COLOR_LINE_SIZE, COLOR_LABEL_SIZE, COLOR_LINE_SPACING, &View,
						Localize("Path color far ahead"), &g_Config.m_NullPathLinerColorFar,
						color_cast<ColorRGBA>(ColorHSLA(DefaultConfig::NullPathLinerColorFar)), false);
					DoLine_ColorPicker(&s_FreezeColor, COLOR_LINE_SIZE, COLOR_LABEL_SIZE, COLOR_LINE_SPACING, &View,
						Localize("Path color while frozen"), &g_Config.m_NullPathLinerColorFreeze,
						color_cast<ColorRGBA>(ColorHSLA(DefaultConfig::NullPathLinerColorFreeze)), false);
					DoLine_ColorPicker(&s_DeathColor, COLOR_LINE_SIZE, COLOR_LABEL_SIZE, COLOR_LINE_SPACING, &View,
						Localize("Kill marker color"), &g_Config.m_NullPathLinerColorDeath,
						color_cast<ColorRGBA>(ColorHSLA(DefaultConfig::NullPathLinerColorDeath)), false);
				});
		}
		break;

	case PAGE_MISC:
	{
		static CCard s_HandsOff;
		Card(MiscPlace(false), {.m_pCard = &s_HandsOff, .m_pTitle = "Hands-off",
			.m_pBlurb = Localize("Click to travel. Drag left to select enemies; drag right to remove enemies or mark friends. Middle-drag or edge to pan."),
			.m_pToggle = &g_Config.m_NullHandsOff, .m_pToggleName = "null_hands_off",
			.m_Feature = CNullAuth::FEATURE_SERIAL},
			Lines(18), {"null_hands_off_idle_look", "null_hands_off_plan_draw", "null_hands_off_remove_defeated", "null_hands_off_risk_map", "null_hands_off_save_friends", "null_hands_off_contact_retreat", "null_hands_off_network_guard", "null_hands_off_rescue_friends", "null_hands_off_rescue_priority", "null_hands_off_manual_takeover", "null_hands_off_takeover_mode", "null_hands_off_takeover_delay", "null_hands_off_target_dummy", "null_hands_off_smart_combat", "null_hands_off_fast_parkour", "null_hands_off_swept_freeze", "null_hands_off_unfreeze_jump", "null_hands_off_avoid_teleports"},
			[&](CUIRect View) {
				CheckBox(&View, &g_Config.m_NullHandsOffManualTakeover, "null_hands_off_manual_takeover", Localize("Take over with WASD"));
				Choice(&View, &g_Config.m_NullHandsOffTakeoverMode, "null_hands_off_takeover_mode",
					{Localize("Turn off"), Localize("Instant resume"), Localize("Timed resume")});
				Slider(&View, &g_Config.m_NullHandsOffTakeoverDelay, "null_hands_off_takeover_delay",
					Localize("Resume delay"), 1, 10, Localize(" s"));
				CheckBox(&View, &g_Config.m_NullHandsOffTargetDummy, "null_hands_off_target_dummy", Localize("Allow targeting own dummy"));
				CheckBox(&View, &g_Config.m_NullHandsOffSmartCombat, "null_hands_off_smart_combat", Localize("Advanced physics combat"));
				CheckBox(&View, &g_Config.m_NullHandsOffFastParkour, "null_hands_off_fast_parkour", Localize("Fast precision parkour"));
				CheckBox(&View, &g_Config.m_NullHandsOffSweptFreeze, "null_hands_off_swept_freeze", Localize("Swept freeze safety check"));
				CheckBox(&View, &g_Config.m_NullHandsOffUnfreezeJump, "null_hands_off_unfreeze_jump", Localize("Unfreeze barrier jumps"));
				CheckBox(&View, &g_Config.m_NullHandsOffAvoidTeleports, "null_hands_off_avoid_teleports", Localize("Avoid unchosen teleports"));
				CheckBox(&View, &g_Config.m_NullHandsOffIdleLook, "null_hands_off_idle_look", Localize("Occasional idle glances"));
				CheckBox(&View, &g_Config.m_NullHandsOffPlanDraw, "null_hands_off_plan_draw", Localize("Show planned movement"));
				CheckBox(&View, &g_Config.m_NullHandsOffRemoveDefeated, "null_hands_off_remove_defeated", Localize("Remove defeated enemies"));
				CheckBox(&View, &g_Config.m_NullHandsOffRiskMap, "null_hands_off_risk_map", Localize("Show risk map"));
				CheckBox(&View, &g_Config.m_NullHandsOffContactRetreat, "null_hands_off_contact_retreat", Localize("Leave risky positions after contact"));
				CheckBox(&View, &g_Config.m_NullHandsOffNetworkGuard, "null_hands_off_network_guard", Localize("Adapt to unstable latency"));
				CheckBox(&View, &g_Config.m_NullHandsOffSaveFriends, "null_hands_off_save_friends", Localize("Rescue selected friends with laser"));
				CheckBox(&View, &g_Config.m_NullHandsOffRescueFriends, "null_hands_off_rescue_friends", Localize("Travel to rescue friends"));
				Choice(&View, &g_Config.m_NullHandsOffRescuePriority, "null_hands_off_rescue_priority",
					{Localize("Enemies first"), Localize("Friends first")});
			});
	}
		Card(MiscPlace(false), {.m_pCard = &s_ModDetector, .m_pTitle = "Mod Detector",
			.m_pBlurb = Localize("Detect listed player names. Names can be impersonated; this does not verify moderator status."),
			.m_pToggle = &g_Config.m_NullModDetector, .m_pToggleName = "null_mod_detector",
			.m_Peek = Lines(2)},
			Lines(2), {"null_mod_detector", "null_mod_detector_warning", "null_mod_detector_disable_avoid"},
			[&](CUIRect View) {
				CheckBox(&View, &g_Config.m_NullModDetectorWarning, "null_mod_detector_warning", Localize("Show MOD DETECTED"));
				CheckBox(&View, &g_Config.m_NullModDetectorDisableAvoid, "null_mod_detector_disable_avoid", Localize("Temporarily disable Avoid"));
			});
		Card(MiscPlace(false), {&s_Bots, Localize("Automation"),
				      Localize("Small actions performed for you, on top of your own input."),
				      0, nullptr, nullptr, false, 0.0f, true},
			Lines(2), {"null_auto_fire", "null_auto_rehook", "null_auto_rehook_ticks"},
			[&](CUIRect View) {
				CheckBox(&View, &g_Config.m_NullAutoFire, "null_auto_fire", Localize("Auto fire"));
				CheckBox(&View, &g_Config.m_NullAutoRehook, "null_auto_rehook", Localize("Auto rehook"));
			});

		Card(MiscPlace(false), {.m_pCard = &s_Fly, .m_pTitle = Localize("Fly mode"),
				      .m_pBlurb = Localize("You steer a marker and the tee is held on it."),
				      .m_pToggle = &g_Config.m_NullFlyMode, .m_pToggleName = "null_flymode",
				      .m_Feature = CNullAuth::FEATURE_FLY},
			Lines(5),
			{"null_flymode", "null_flymode_speed", "null_flymode_horizon", "null_flymode_safety_ticks",
				"null_flymode_path_nodes", "null_flymode_profile"},
			[&](CUIRect View) {
				Slider(&View, &g_Config.m_NullFlyModeSpeed, "null_flymode_speed", Localize("Marker speed"), 50, 4000, "");
				Slider(&View, &g_Config.m_NullFlyModeHorizon, "null_flymode_horizon", Localize("Lookahead"), 4, 80, Localize(" ticks"));
				Slider(&View, &g_Config.m_NullFlyModeSafetyTicks, "null_flymode_safety_ticks", Localize("Check this far beyond each move"), 0, 60, Localize(" ticks"));
				Slider(&View, &g_Config.m_NullFlyModePathNodes, "null_flymode_path_nodes", Localize("Route search effort (tiles)"), 500, 2000000, "");
				CheckBox(&View, &g_Config.m_NullFlyModeProfile, "null_flymode_profile", Localize("Report planning time to the console"));
			});

		{
			Card(MiscPlace(false), {&s_Routing, Localize("Pathfinding"),
					      Localize("Routes around obstacles instead of into them."),
					      1, &g_Config.m_NullFlyModePathfinder, "null_flymode_pathfinder"},
				Lines(3),
				{"null_flymode_pathfinder", "null_flymode_path_draw", "null_flymode_path_avoid_freeze", "null_flymode_path_interval"},
				[&](CUIRect View) {
					CheckBox(&View, &g_Config.m_NullFlyModePathDraw, "null_flymode_path_draw", Localize("Show the route"));
					CheckBox(&View, &g_Config.m_NullFlyModePathAvoidFreeze, "null_flymode_path_avoid_freeze", Localize("Keep the route out of freeze"));
					Slider(&View, &g_Config.m_NullFlyModePathInterval, "null_flymode_path_interval", Localize("Recalculate every"), 1, 200, Localize(" ticks"));
				});

			Card(MiscPlace(false), {&s_FlyWorld, Localize("How much of the map it scans"),
					      Localize("Larger is more thorough but slower."),
					      1, nullptr, nullptr, true},
				Lines(2), {"null_flymode_hook_angles", "null_flymode_sim_radius"},
				[&](CUIRect View) {
					Slider(&View, &g_Config.m_NullFlyModeHookAngles, "null_flymode_hook_angles", Localize("Surface scan resolution"), 8, 128, "");
					Slider(&View, &g_Config.m_NullFlyModeSimRadius, "null_flymode_sim_radius", Localize("Simulated surroundings"), 0, 4000, "");
				});
		}

		Card(MiscPlace(true), {.m_pCard = &s_Identity, .m_pTitle = Localize("Server identity"),
				      .m_pBlurb = Localize("Changes the client information sent at the next 0.6 connection."),
				      .m_Plain = true, .m_Feature = CNullAuth::FEATURE_VERSIONSPOOF},
			Lines(2), {"null_identity_profile"}, [&](CUIRect View) {
				Choice(&View, &g_Config.m_NullIdentityProfile, "null_identity_profile", {Localize("Current"), "DDNet", "TClient"});
				Choice(&View, &g_Config.m_NullIdentityProfile, "null_identity_profile", {"BestClient", Localize("Rotate on reconnect")}, 3);
			});

		Card(MiscPlace(true), {.m_pCard = &s_Version, .m_pTitle = Localize("Version spoofing"),
				      .m_pBlurb = Localize("Custom version sent when Server identity is set to Current."),
				      .m_pToggle = &g_Config.m_NullVersionSpoof, .m_pToggleName = "null_version_spoof",
				      .m_Peek = Lines(1), .m_Feature = CNullAuth::FEATURE_VERSIONSPOOF},
			Lines(2), {"null_version_spoof", "null_version_str", "null_version_num"},
			[&](CUIRect View) {
				// The name on show, and the number behind the gear. They are told
				// apart because they are different kinds of thing: one is a label,
				// the other is a handshake a server withholds features on, and
				// putting them side by side would say they cost the same.
				static CLineInput s_VersionInput(g_Config.m_NullVersionStr, sizeof(g_Config.m_NullVersionStr));
				TextField(&View, &s_VersionInput, "null_version_str", Localize("Report as"),
					Localize("DDNet, no build hash"));
				Slider(&View, &g_Config.m_NullVersionNum, "null_version_num", Localize("Version number"), 0, 100000, "");
			});

		Card(MiscPlace(true), {&s_Protections, Localize("Protections"),
				      Localize("What this client reports about itself to a server."),
				      0, nullptr, nullptr, false, 0.0f, true},
			Lines(1), {"null_random_timeout_seed"},
			[&](CUIRect View) {
				CheckBox(&View, &g_Config.m_NullRandomTimeoutSeed, "null_random_timeout_seed", Localize("Randomize timeout code"));
			});

		Card(MiscPlace(true), {&s_FakeAim, Localize("Fake aim"),
				      Localize("Reports a different aim direction than the one you use."),
				      0, &g_Config.m_NullFakeAim, "null_fake_aim",
				      false, Lines(2) + LINE_SIZE},
			Lines(4) + LINE_SIZE * 2, {"null_fake_aim", "null_fake_aim_mode", "null_fake_aim_spin",
				"null_fake_aim_send_always", "null_fake_aim_visible"},
			[&](CUIRect View) {
				// The six modes as two rows of three. Across one row they would be
				// slivers with the words cut off, and a mode you cannot read the name
				// of is a number again.
				Choice(&View, &g_Config.m_NullFakeAimMode, "null_fake_aim_mode",
					{Localize("Mouse"), Localize("Robot"), Localize("Spin")}, 0);
				Choice(&View, &g_Config.m_NullFakeAimMode, "null_fake_aim_mode",
					{Localize("Random"), Localize("Reverse"), Localize("Nearest")}, 3);
				View.HSplitTop(LINE_SPACING, nullptr, &View);
				Slider(&View, &g_Config.m_NullFakeAimSpin, "null_fake_aim_spin", Localize("Turn speed"), 10, 3600, Localize("°/s"));
				CheckBox(&View, &g_Config.m_NullFakeAimSendAlways, "null_fake_aim_send_always", Localize("Send on every tick it moves"));
				CheckBox(&View, &g_Config.m_NullFakeAimVisible, "null_fake_aim_visible", Localize("Preview what others see"));
			});

		Card(MiscPlace(true), {&s_Other, Localize("Other"),
				      Localize("Miscellaneous options that change what this client sends."),
				      0, nullptr, nullptr, false, 0.0f, true},
			Lines(4), {"null_kill_on_freeze", "null_kill_on_deep_freeze", "null_hide_chat_bubble", "null_play_in_menu"},
			[&](CUIRect View) {
				CheckBox(&View, &g_Config.m_NullKillOnFreeze, "null_kill_on_freeze", Localize("Kill on freeze"));
				CheckBox(&View, &g_Config.m_NullKillOnDeepFreeze, "null_kill_on_deep_freeze", Localize("Kill on deep freeze"));
				CheckBox(&View, &g_Config.m_NullHideChatBubble, "null_hide_chat_bubble", Localize("Hide chat bubble"), CNullAuth::FEATURE_HIDE_CHAT);
				CheckBox(&View, &g_Config.m_NullPlayInMenu, "null_play_in_menu", Localize("Keep playing while the menu is open"), CNullAuth::FEATURE_MISC_MENUPLAY);
			});

		{
			// Named snapshots of every setting, and the folder to share them from. The file
			// work and the safety live in CNullProfiles; this is only the face of it. The
			// list is cached and re-read after a save or delete, not rebuilt every frame.
			static std::vector<std::string> s_vProfiles;
			static bool s_ProfilesDirty = true;
			if(s_ProfilesDirty)
			{
				GameClient()->m_NullProfiles.List(&s_vProfiles);
				s_ProfilesDirty = false;
			}

			constexpr int MAX_SHOWN = 12;
			const int NumShown = std::min((int)s_vProfiles.size(), MAX_SHOWN);
			const int ListRows = s_vProfiles.empty() ? 1 : NumShown;
			const float ContentHeight = Lines(2) + Lines(ListRows);

			// Saved profiles follow the Fly family at the bottom of the left column.
			// In single-column layout they remain the final section.
			Card(MiscPlace(false), {.m_pCard = &s_Profiles, .m_pTitle = Localize("Profiles"),
					      .m_pBlurb = Localize("Save all settings under a name; the file is yours to share."),
					      .m_Plain = true, .m_Feature = CNullAuth::FEATURE_PROFILES},
				ContentHeight, {},
				[&](CUIRect View) {
					static char s_aName[64] = "";
					static CLineInput s_NameInput(s_aName, sizeof(s_aName));
					TextField(&View, &s_NameInput, "", Localize("Profile name"), Localize("my settings"));

					// Save, Load and Delete act on the typed name; Folder opens the directory
					// so a profile can be handed to somebody or dropped in from someone else.
					CUIRect Row;
					View.HSplitTop(LINE_SIZE, &Row, &View);
					View.HSplitTop(LINE_SPACING, nullptr, &View);
					CUIRect aBtn[4];
					CUIRect Rest = Row;
					for(int i = 0; i < 4; ++i)
					{
						Rest.VSplitLeft(Row.w / 4.0f, &aBtn[i], &Rest);
						if(i < 3)
							aBtn[i].VSplitRight(4.0f, &aBtn[i], nullptr);
					}
					const bool HasName = s_aName[0] != '\0';
					static CButtonContainer s_Save, s_Load, s_Del, s_Folder;
					if(DoButton_Menu(&s_Save, Localize("Save"), 0, &aBtn[0]) && HasName)
					{
						GameClient()->m_NullProfiles.Save(s_aName);
						s_ProfilesDirty = true;
					}
					if(DoButton_Menu(&s_Load, Localize("Load"), 0, &aBtn[1]) && HasName)
						GameClient()->m_NullProfiles.Load(s_aName);
					if(DoButton_Menu(&s_Del, Localize("Delete"), 0, &aBtn[2]) && HasName)
					{
						GameClient()->m_NullProfiles.Delete(s_aName);
						s_ProfilesDirty = true;
					}
					if(DoButton_Menu(&s_Folder, Localize("Folder"), 0, &aBtn[3]))
						GameClient()->m_NullProfiles.OpenFolder();

					// The saved profiles: a name that fills the field, then load and delete.
					if(s_vProfiles.empty())
					{
						View.HSplitTop(LINE_SIZE, &Row, &View);
						SLabelProperties Props;
						Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.45f));
						Ui()->DoLabel(&Row, Localize("No profiles saved yet"), 12.0f, TEXTALIGN_ML, Props);
					}
					else
					{
						static CButtonContainer s_aPick[MAX_SHOWN], s_aRowLoad[MAX_SHOWN], s_aRowDel[MAX_SHOWN];
						const int N = std::min((int)s_vProfiles.size(), MAX_SHOWN);
						for(int i = 0; i < N; ++i)
						{
							View.HSplitTop(LINE_SIZE, &Row, &View);
							View.HSplitTop(LINE_SPACING, nullptr, &View);
							const char *pName = s_vProfiles[i].c_str();
							CUIRect NameArea, LoadB, DelB;
							Row.VSplitRight(52.0f, &Row, &DelB);
							Row.VSplitRight(4.0f, &Row, nullptr);
							Row.VSplitRight(52.0f, &Row, &LoadB);
							Row.VSplitRight(4.0f, &Row, nullptr);
							NameArea = Row;
							if(DoButton_Menu(&s_aPick[i], pName, 0, &NameArea, BUTTONFLAG_LEFT, nullptr, IGraphics::CORNER_ALL, 5.0f, 0.0f, ColorRGBA(1.0f, 1.0f, 1.0f, 0.15f)))
								s_NameInput.Set(pName);
							if(DoButton_Menu(&s_aRowLoad[i], Localize("Load"), 0, &LoadB))
								GameClient()->m_NullProfiles.Load(pName);
							if(DoButton_Menu(&s_aRowDel[i], Localize("Delete"), 0, &DelB))
							{
								GameClient()->m_NullProfiles.Delete(pName);
								s_ProfilesDirty = true;
							}
						}
					}
				});
		}
		break;

	case PAGE_BINDS:
	{
		// Laid out like the game's own Controls tab: two columns of rows, grouped under
		// section headings, rather than one long undivided list. Rows never open, so their
		// heights are fixed - which means the shorter column can safely take the next
		// section without anything ever rearranging under the cursor.
		int BindCount = 0;
		const CNullBinds::SBindable *pBinds = CNullBinds::Table(BindCount);
		static CButtonContainer s_aReaders[40];
		static CButtonContainer s_aClears[40];

		const char *apCatName[CNullBinds::NUM_CATEGORIES] = {};
		apCatName[CNullBinds::CAT_SURVIVAL] = Localize("Survival");
		apCatName[CNullBinds::CAT_COMBAT] = Localize("Combat");
		apCatName[CNullBinds::CAT_AIMBOT] = Localize("Aimbot");
		apCatName[CNullBinds::CAT_FLY] = Localize("Fly");
		apCatName[CNullBinds::CAT_MISC] = Localize("Misc");

		for(int Cat = 0; Cat < CNullBinds::NUM_CATEGORIES; Cat++)
		{
			bool Any = false;
			for(int i = 0; i < BindCount; i++)
				if(pBinds[i].m_Category == Cat)
				{
					Any = true;
					break;
				}
			if(!Any)
				continue;

			// The shorter column takes the whole section.
			CUIRect *pCol = (Layout == LAYOUT_DOUBLE && Right.y < Left.y) ? &Right : &Left;

			CUIRect Head;
			pCol->HSplitTop(18.0f, &Head, pCol);
			pCol->HSplitTop(4.0f, nullptr, pCol);
			if(s_ScrollRegion.AddRect(Head))
			{
				SLabelProperties HeadProps;
				HeadProps.SetColor(ColorRGBA(0.55f, 0.85f, 1.0f, 0.9f));
				Ui()->DoLabel(&Head, apCatName[Cat], 13.0f, TEXTALIGN_ML, HeadProps);
			}

			for(int i = 0; i < BindCount && i < (int)std::size(s_aReaders); i++)
			{
				const CNullBinds::SBindable &Bind = pBinds[i];
				if(Bind.m_Category != Cat)
					continue;
				const bool BindLocked = !GameClient()->m_NullBinds.Entitled(Bind);

				CUIRect Row;
				pCol->HSplitTop(28.0f, &Row, pCol);
				pCol->HSplitTop(LINE_SPACING, nullptr, pCol);
				if(!s_ScrollRegion.AddRect(Row))
					continue;

				Style.Surface(Row, 0.06f);
				CUIRect Inner;
				Row.Margin(4.0f, &Inner);
				CUIRect Label, Reader;
				Inner.VSplitRight(140.0f, &Label, &Reader);

				SLabelProperties NameProps;
				NameProps.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, BindLocked ? 0.45f : 0.9f));
				Ui()->DoLabel(&Label, Localize(Bind.m_pName), 13.0f, TEXTALIGN_ML, NameProps);

				if(BindLocked)
				{
					// Shown but not bindable - the shop window for what a higher tier adds.
					DrawSubLock(Reader, 12.0f);
				}
				else
				{
					const CBindSlot Current(*Bind.m_pKey, KeyModifier::NONE);
					const CKeyBinder::CKeyReaderResult Res =
						GameClient()->m_KeyBinder.DoKeyReader(&s_aReaders[i], &s_aClears[i], &Reader, Current, false);
					if(!Res.m_Aborted && !(Res.m_Bind == Current))
						*Bind.m_pKey = Res.m_Bind.m_Key; // just the key; modifiers are v2
				}
			}

			pCol->HSplitTop(MARGIN, nullptr, pCol);
		}
		break;
	}

	case PAGE_DIAGNOSTICS:
		// The base variables behind every calculation - kept at the top of the page
		// because they are the ones that matter most and cost the most.
		Card(&Column, {.m_pCard = &s_Budget, .m_pTitle = Localize("Calculation depth"),
				      .m_pBlurb = Localize("The base variables behind every calculation. Raising these can cause serious FPS drops."),
				      .m_Feature = CNullAuth::FEATURE_DIAGNOSTICS},
			Lines(4), {"null_godmode_sim_radius", "null_godmode_player_radius", "null_godmode_adversarial",
				"null_godmode_hook_angles"},
			[&](CUIRect View) {
				Slider(&View, &g_Config.m_NullGodModeSimRadius, "null_godmode_sim_radius", Localize("Simulated surroundings"), 0, 4000, "");
				Slider(&View, &g_Config.m_NullGodModePlayerRadius, "null_godmode_player_radius", Localize("But watch players within"), 0, 8000, "");
				Slider(&View, &g_Config.m_NullGodModeAdversarial, "null_godmode_adversarial", Localize("Assume other players are attacking"), 0, 2, "");
				Slider(&View, &g_Config.m_NullGodModeHookAngles, "null_godmode_hook_angles", Localize("Surface scan resolution"), 8, 128, "");
			});

		Card(&Column, {.m_pCard = &s_Readouts, .m_pTitle = Localize("Debug overlay"),
				      .m_pBlurb = Localize("Shows what Avoid Freeze and the aimbot are calculating and thinking, live. For developers."),
				      .m_pToggle = &g_Config.m_NullGodModeDebug, .m_pToggleName = "null_godmode_debug",
				      .m_Feature = CNullAuth::FEATURE_DIAGNOSTICS},
			Lines(1), {"null_godmode_debug", "null_godmode_trace"},
			[&](CUIRect View) {
				CheckBox(&View, &g_Config.m_NullGodModeTrace, "null_godmode_trace", Localize("Write the last 100 ticks to a file on death"));
			});

		Card(&Column, {.m_pCard = &s_RescueVisuals, .m_pTitle = Localize("Rescue simulation paths (for developers)"),
			.m_pBlurb = Localize("Samples real rescue plans for video capture. Adds drawing overhead; does not run extra simulations."),
			.m_pToggle = &g_Config.m_NullGodModeVisuals, .m_pToggleName = "null_godmode_visuals"},
			Lines(9), {"null_godmode_visuals", "null_godmode_visuals_selected", "null_godmode_visual_count", "null_godmode_visual_history", "null_godmode_visual_animation", "null_godmode_visual_speed", "null_godmode_visual_duration", "null_godmode_visual_ends"}, [&](CUIRect View) {
				CheckBox(&View, &g_Config.m_NullGodModeVisualsSelected, "null_godmode_visuals_selected", Localize("Show only the selected rescue path"));
				Slider(&View, &g_Config.m_NullGodModeVisualCount, "null_godmode_visual_count", Localize("Visible paths"), 1, 256, "");
				Slider(&View, &g_Config.m_NullGodModeVisualHistory, "null_godmode_visual_history", Localize("Recent calculation snapshots"), 1, 8, "");
				Slider(&View, &g_Config.m_NullGodModeVisualAnimation, "null_godmode_visual_animation", Localize("Animation: 0 instant, 1 reveal, 2 loop"), 0, 2, "");
				Slider(&View, &g_Config.m_NullGodModeVisualSpeed, "null_godmode_visual_speed", Localize("Playback speed"), 25, 400, "%");
				Slider(&View, &g_Config.m_NullGodModeVisualDuration, "null_godmode_visual_duration", Localize("Visible duration"), 250, 5000, "ms");
				CheckBox(&View, &g_Config.m_NullGodModeVisualEnds, "null_godmode_visual_ends", Localize("Mark predicted freeze and death endpoints"));
				CUIRect Status, Button;
				View.HSplitTop(LINE_SIZE, &Status, &View);
				View.HSplitTop(LINE_SPACING, nullptr, &View);
				Ui()->DoLabel(&Status, Localize(GameClient()->m_GodMode.HasVisualScene() ? "Calculation ready: open this run's demo without closing the client." : "No calculation yet: enable Avoid and perform a rescue."), 11.0f, TEXTALIGN_ML);
				View.HSplitTop(LINE_SIZE, &Button, &View);
				static CButtonContainer s_ReplayRescue;
				if(DoButton_Menu(&s_ReplayRescue, Localize("Replay calculation in demo"), 0, &Button))
				{
					Console()->ExecuteLine("rescue_scene", -1);
					if(Client()->State() == IClient::STATE_DEMOPLAYBACK && GameClient()->m_GodMode.HasVisualScene()) SetActive(false);
				}
			});

		// The ring around the tee is its own card, not a line inside the readout above, so it can be
		// turned off without first turning the "what it's thinking" readout on (that card folds its
		// body away when its switch is off, which used to hide this control). A plain card with no
		// header switch keeps the checkbox always reachable, right below the thinking readout.
		Card(&Column, {.m_pCard = &s_Ring, .m_pTitle = Localize("Ring around the tee"),
				      .m_pBlurb = Localize("A ring around your tee while god mode is acting. Turn it off for a cleaner view."),
				      .m_Feature = CNullAuth::FEATURE_DIAGNOSTICS},
			Lines(1), {"null_godmode_indicator"},
			[&](CUIRect View) {
				CheckBox(&View, &g_Config.m_NullGodModeIndicator, "null_godmode_indicator", Localize("Show the ring while it acts"));
			});

		// Its own card and not a line under the god mode readout, because it is a
		// different recording of a different thing. That one is a survival decision
		// over a hundred ticks; this is a fight over thirty-two, with a picture.
		Card(&Column, {.m_pCard = &s_Autopsy, .m_pTitle = Localize("Fight replay"),
				      .m_pBlurb = Localize("Writes a very detailed report of your deaths and saves it. For developers."),
				      .m_Feature = CNullAuth::FEATURE_DIAGNOSTICS},
			Lines(1), {"null_autopsy"},
			[&](CUIRect View) {
				Choice(&View, &g_Config.m_NullAutopsy, "null_autopsy",
					{Localize("Off"), Localize("When you finish"), Localize("And when you finish someone off")});
			});

#if !NULL_OPEN_SOURCE
		// Ads disclosure. In a Free build the promo whispers are mandatory - so this is a locked,
		// display-only row, on and marked REQUIRED. In Plus/Elite they are optional and off by
		// default, so it is a normal editable switch the owner may turn on to help spread the client.
#if !NULL_HAS_PLUS
		Card(&Column, {.m_pCard = &s_Ads, .m_pTitle = Localize("Ads"),
				      .m_pBlurb = Localize("Occasionally whispers nullclient.fun to a random player. Upgrade to make this optional."),
				      .m_pBadge = Localize("REQUIRED")},
			Lines(1), {},
			[&](CUIRect View) {
				CUIRect Button;
				View.HSplitTop(LINE_SIZE, &Button, &View);
				View.HSplitTop(LINE_SPACING, nullptr, &View);
				// Display only: shown on and locked - a free user cannot turn it off.
				static int s_AdsBox;
				const void *pHotBefore = Ui()->NextHotItem();
				DoButton_CheckBox(&s_AdsBox, Localize("Whisper Null to strangers on the server"), 1, &Button);
				Ui()->SetHotItem(pHotBefore);
				DrawSubLock(Button, 10.0f);
			});
#else
		Card(&Column, {.m_pCard = &s_Ads, .m_pTitle = Localize("Ads"),
				      .m_pBlurb = Localize("Off by default. Turn on to occasionally whisper nullclient.fun to a random player and help spread the client.")},
			Lines(1), {"null_ads"},
			[&](CUIRect View) {
				CheckBox(&View, &g_Config.m_NullAds, "null_ads", Localize("Whisper Null to strangers on the server"));
			});
#endif
#endif
		break;

	default:
		break;
	}

	// A little air under the last block, so the page ends rather than stopping.
	// On a two column page that is measured from whichever side ended lower.
	if(Layout == LAYOUT_DOUBLE)
		Column = Left.y >= Right.y ? Left : Right;
	CUIRect Tail;
	Column.HSplitTop(MARGIN, &Tail, &Column);
	s_ScrollRegion.AddRect(Tail);

	s_ScrollRegion.End();
}

void CMenus::RenderSettingsNullWarlist(CUIRect MainView)
{
	CNullWarlist &Warlist = GameClient()->NullWarlist();

	constexpr float HEADER = 24.0f;
	constexpr float ROW = 26.0f;
	constexpr float GAP = 8.0f;
	const ColorRGBA PanelBg(1.0f, 1.0f, 1.0f, 0.03f);
	const ColorRGBA RowHot(1.0f, 1.0f, 1.0f, 0.06f);
	const ColorRGBA RowSel(0.16f, 0.59f, 1.0f, 0.16f);

	// The selected category, held across frames and clamped every frame so a delete or a
	// reload can never leave it pointing past the end of the book.
	static int s_Selected = 0;
	if(s_Selected < 0 || s_Selected >= Warlist.NumCategories())
		s_Selected = Warlist.WarIndex();

	// Three panels: the categories, the selected one's members, and the players on the
	// server right now. Left narrow, the other two share the rest.
	CUIRect Left, Rest, Middle, Right;
	MainView.VSplitLeft(MainView.w * 0.30f, &Left, &Rest);
	Rest.VSplitLeft(GAP, nullptr, &Rest);
	Rest.VSplitRight(Rest.w * 0.5f, &Middle, &Right);
	Middle.VSplitRight(GAP, &Middle, nullptr);

	const auto Panel = [&](CUIRect Rect, const char *pTitle) -> CUIRect {
		Rect.Draw(PanelBg, IGraphics::CORNER_ALL, 6.0f);
		CUIRect Head, Body;
		Rect.HSplitTop(HEADER, &Head, &Body);
		Head.VMargin(8.0f, &Head);
		SLabelProperties Props;
		Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.8f));
		Ui()->DoLabel(&Head, pTitle, 13.0f, TEXTALIGN_ML, Props);
		Body.Margin(6.0f, &Body);
		return Body;
	};

	// ------------------------------------------------------------- categories --
	{
		CUIRect Body = Panel(Left, Localize("Categories"));

		// The maker at the top: a name box and a button, so a new category is one line.
		CUIRect Maker, NewBtn;
		Body.HSplitTop(ROW, &Maker, &Body);
		Body.HSplitTop(GAP, nullptr, &Body);
		Maker.VSplitRight(64.0f, &Maker, &NewBtn);
		Maker.VSplitRight(6.0f, &Maker, nullptr);

		static char s_aNewName[CNullWarlist::MAX_NAME_LEN] = "";
		static CLineInput s_NewInput(s_aNewName, sizeof(s_aNewName));
		s_NewInput.SetEmptyText(Localize("New category"));
		Ui()->DoEditBox(&s_NewInput, &Maker, 12.0f);

		static CButtonContainer s_NewBtn;
		if(DoButton_Menu(&s_NewBtn, Localize("Add"), 0, &NewBtn) && s_aNewName[0] != '\0')
		{
			const int Made = Warlist.CreateCategory(s_aNewName);
			if(Made >= 0)
				s_Selected = Made;
			s_NewInput.Set("");
		}

		// The actions on the selected category sit at the BOTTOM, split off before the list
		// so the list gets whatever height is left and scrolls inside it. HSplitBottom keeps
		// the remaining top in the first out-param and hands the cut piece to the second - so
		// Body stays the list area and the button/line take one row each off the bottom.
		CUIRect ColorLine, DeleteBtn;
		Body.HSplitBottom(ROW, &Body, &DeleteBtn);
		Body.HSplitBottom(GAP, &Body, nullptr);
		Body.HSplitBottom(ROW, &Body, &ColorLine);
		Body.HSplitBottom(GAP, &Body, nullptr);

		// The colour picker works on a config-style HSL int, so the category's colour is
		// packed into one each frame, handed to the picker, and written back on any change.
		const CNullWarlist::SCategory *pSel = Warlist.Category(s_Selected);
		if(pSel != nullptr)
		{
			unsigned Packed = color_cast<ColorHSLA>(pSel->m_Color).Pack(false);
			const unsigned Before = Packed;
			static CButtonContainer s_ColorReset;
			DoLine_ColorPicker(&s_ColorReset, ROW, 13.0f, 0.0f, &ColorLine, Localize("Category color"),
				&Packed, ColorRGBA(0.9f, 0.22f, 0.22f), false);
			if(Packed != Before)
				Warlist.SetColor(s_Selected, color_cast<ColorRGBA>(ColorHSLA(Packed)));

			static CButtonContainer s_DeleteBtn;
			if(pSel->m_Builtin)
			{
				DeleteBtn.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.03f), IGraphics::CORNER_ALL, 4.0f);
				SLabelProperties Props;
				Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.35f));
				Ui()->DoLabel(&DeleteBtn, Localize("war is permanent"), 11.0f, TEXTALIGN_MC, Props);
			}
			else if(DoButton_Menu(&s_DeleteBtn, Localize("Delete category"), 0, &DeleteBtn))
			{
				Warlist.DeleteCategory(s_Selected);
				s_Selected = Warlist.WarIndex();
			}
		}

		// The list of categories, each a clickable row: colour swatch, name, member count.
		static CButtonContainer s_aCatIds[CNullWarlist::MAX_CATEGORIES];
		static CScrollRegion s_CatScroll;
		CScrollRegionParams Params;
		Params.m_ScrollUnit = 3.0f * ROW;
		Ui()->ClipEnable(&Body);
		s_CatScroll.Begin(&Body, &Params);
		for(int i = 0; i < Warlist.NumCategories() && i < CNullWarlist::MAX_CATEGORIES; i++)
		{
			const CNullWarlist::SCategory *pCat = Warlist.Category(i);
			CUIRect Row;
			Body.HSplitTop(ROW, &Row, &Body);
			Body.HSplitTop(2.0f, nullptr, &Body);
			if(!s_CatScroll.AddRect(Row))
				continue;

			if(Ui()->DoButtonLogic(&s_aCatIds[i], 0, &Row, BUTTONFLAG_LEFT))
				s_Selected = i;
			if(i == s_Selected)
				Row.Draw(RowSel, IGraphics::CORNER_ALL, 4.0f);
			else if(Ui()->HotItem() == &s_aCatIds[i])
				Row.Draw(RowHot, IGraphics::CORNER_ALL, 4.0f);

			CUIRect Swatch, Name;
			Row.VSplitLeft(ROW, &Swatch, &Name);
			Swatch.Margin(6.0f, &Swatch);
			Swatch.Draw(pCat->m_Color, IGraphics::CORNER_ALL, 3.0f);

			char aName[64];
			str_format(aName, sizeof(aName), "%s  (%d)", pCat->m_Name.c_str(), (int)pCat->m_vMembers.size());
			Ui()->DoLabel(&Name, aName, 12.0f, TEXTALIGN_ML, SLabelProperties());
		}
		s_CatScroll.End();
		Ui()->ClipDisable();
	}

	// ---------------------------------------------------------------- members --
	{
		const CNullWarlist::SCategory *pSel = Warlist.Category(s_Selected);
		char aTitle[80];
		str_format(aTitle, sizeof(aTitle), Localize("Members of '%s'"), pSel != nullptr ? pSel->m_Name.c_str() : "");
		CUIRect Body = Panel(Middle, aTitle);

		static CButtonContainer s_aDelIds[MAX_CLIENTS];
		static CScrollRegion s_MemberScroll;
		CScrollRegionParams Params;
		Params.m_ScrollUnit = 3.0f * ROW;
		Ui()->ClipEnable(&Body);
		s_MemberScroll.Begin(&Body, &Params);
		const int Count = pSel != nullptr ? (int)pSel->m_vMembers.size() : 0;
		if(Count == 0)
		{
			CUIRect Row;
			Body.HSplitTop(ROW, &Row, &Body);
			if(s_MemberScroll.AddRect(Row))
			{
				SLabelProperties Props;
				Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.35f));
				Ui()->DoLabel(&Row, Localize("No one here yet"), 11.0f, TEXTALIGN_MC, Props);
			}
		}
		for(int i = 0; i < Count; i++)
		{
			CUIRect Row;
			Body.HSplitTop(ROW, &Row, &Body);
			Body.HSplitTop(2.0f, nullptr, &Body);
			if(!s_MemberScroll.AddRect(Row))
				continue;
			if(Ui()->HotItem() == &s_aDelIds[i % MAX_CLIENTS])
				Row.Draw(RowHot, IGraphics::CORNER_ALL, 4.0f);

			CUIRect Name, Del;
			Row.VSplitRight(ROW, &Name, &Del);
			SLabelProperties Props;
			Props.SetColor(pSel->m_Color);
			Name.VSplitLeft(6.0f, nullptr, &Name);
			Ui()->DoLabel(&Name, pSel->m_vMembers[i].c_str(), 12.0f, TEXTALIGN_ML, Props);

			Del.Margin(4.0f, &Del);
			if(Ui()->DoButtonLogic(&s_aDelIds[i % MAX_CLIENTS], 0, &Del, BUTTONFLAG_LEFT))
			{
				Warlist.RemoveMember(s_Selected, pSel->m_vMembers[i].c_str());
				break; // the vector just changed; stop touching it this frame
			}
			SLabelProperties XProps;
			XProps.SetColor(ColorRGBA(1.0f, 0.5f, 0.5f, Ui()->HotItem() == &s_aDelIds[i % MAX_CLIENTS] ? 1.0f : 0.7f));
			Ui()->DoLabel(&Del, "x", 14.0f, TEXTALIGN_MC, XProps);
		}
		s_MemberScroll.End();
		Ui()->ClipDisable();
	}

	// ---------------------------------------------------------------- players --
	{
		CUIRect Body = Panel(Right, Localize("Players"));

		static CButtonContainer s_aPlayerIds[MAX_CLIENTS];
		static CScrollRegion s_PlayerScroll;
		CScrollRegionParams Params;
		Params.m_ScrollUnit = 3.0f * ROW;
		Ui()->ClipEnable(&Body);
		s_PlayerScroll.Begin(&Body, &Params);

		const CNullWarlist::SCategory *pSelCat = Warlist.Category(s_Selected);
		const ColorRGBA SelColor = pSelCat != nullptr ? pSelCat->m_Color : ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f);
		const int LocalId = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
		const int DummyId = GameClient()->m_aLocalIds[1 - g_Config.m_ClDummy];
		int Shown = 0;
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			const CGameClient::CClientData &ClientData = GameClient()->m_aClients[i];
			if(!ClientData.m_Active || i == LocalId || i == DummyId || ClientData.m_aName[0] == '\0')
				continue;
			Shown++;

			CUIRect Row;
			Body.HSplitTop(ROW + 4.0f, &Row, &Body);
			Body.HSplitTop(2.0f, nullptr, &Body);
			if(!s_PlayerScroll.AddRect(Row))
				continue;

			const bool Member = Warlist.IsMember(s_Selected, ClientData.m_aName);
			if(Ui()->DoButtonLogic(&s_aPlayerIds[i], 0, &Row, BUTTONFLAG_LEFT))
			{
				// One click toggles this player in the selected category.
				if(Member)
					Warlist.RemoveMember(s_Selected, ClientData.m_aName);
				else
					Warlist.AddMember(s_Selected, ClientData.m_aName);
			}
			if(Ui()->HotItem() == &s_aPlayerIds[i])
				Row.Draw(RowHot, IGraphics::CORNER_ALL, 4.0f);

			// The skin, drawn like the scoreboard does, then the name beside it.
			CTeeRenderInfo TeeInfo = ClientData.m_RenderInfo;
			TeeInfo.m_Size = ROW;
			vec2 OffsetToMid;
			CRenderTools::GetRenderTeeOffsetToRenderedTee(CAnimState::GetIdle(), &TeeInfo, OffsetToMid);
			const vec2 TeePos = vec2(Row.x + 18.0f, Row.y + Row.h / 2.0f + OffsetToMid.y);
			RenderTools()->RenderTee(CAnimState::GetIdle(), &TeeInfo, EMOTE_NORMAL, vec2(1.0f, 0.0f), TeePos);

			CUIRect Name = Row;
			Name.VSplitLeft(ROW + 8.0f, nullptr, &Name);
			ColorRGBA NameColor(1.0f, 1.0f, 1.0f, 0.9f);
			Warlist.ColorForName(ClientData.m_aName, &NameColor);
			SLabelProperties Props;
			Props.SetColor(NameColor);
			Ui()->DoLabel(&Name, ClientData.m_aName, 12.0f, TEXTALIGN_ML, Props);

			if(Member)
			{
				CUIRect Tick;
				Row.VSplitRight(ROW, nullptr, &Tick);
				SLabelProperties TickProps;
				TickProps.SetColor(SelColor);
				Ui()->DoLabel(&Tick, "\xE2\x9C\x93", 13.0f, TEXTALIGN_MC, TickProps);
			}
		}
		if(Shown == 0)
		{
			CUIRect Row;
			Body.HSplitTop(ROW, &Row, &Body);
			if(s_PlayerScroll.AddRect(Row))
			{
				SLabelProperties Props;
				Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.35f));
				Ui()->DoLabel(&Row, Localize("Join a server to see players"), 11.0f, TEXTALIGN_MC, Props);
			}
		}
		s_PlayerScroll.End();
		Ui()->ClipDisable();
	}
}

void CMenus::ResetSettingsNull()
{
	GameClient()->m_GodMode.m_AvoidModes.Forget();
	// Driven straight off the variable list, so a setting added to
	// null_variables.h is covered here without anyone having to remember to.
#define MACRO_CONFIG_INT(Name, ScriptName, Def, Min, Max, Flags, Desc) ConfigManager()->Reset(#ScriptName);
#define MACRO_CONFIG_COL(Name, ScriptName, Def, Flags, Desc) ConfigManager()->Reset(#ScriptName);
#define MACRO_CONFIG_STR(Name, ScriptName, Len, Def, Flags, Desc) ConfigManager()->Reset(#ScriptName);
#include <game/client/null/null_variables.h>
#undef MACRO_CONFIG_INT
#undef MACRO_CONFIG_COL
#undef MACRO_CONFIG_STR
}

// The TAS page. Deliberately plain next to the Null page's card grid - this is Phase 1:
// the record / play / save / load spine plus the start-and-path drawing, with the timeline
// editor and the offline simulation world to come. Reveal it with null_tas_enabled.
void CMenus::RenderSettingsTas(CUIRect MainView)
{
	const CNullStyle &Style = GameClient()->m_NullStyle;
	CNullTas &Tas = GameClient()->m_NullTas;

	// ---- banner ----
	CUIRect Banner, BannerStrip;
	MainView.HSplitTop(BANNER_HEIGHT, &Banner, &MainView);
	Banner.HSplitBottom(BANNER_STRIP_HEIGHT, &Banner, &BannerStrip);
	Style.Rule(BannerStrip);

	CUIRect Title, Readout;
	Banner.VSplitLeft(240.0f, &Title, &Readout);
	CUIRect TitleTop, TitleSub;
	Title.HSplitTop(24.0f, &TitleTop, &TitleSub);
	SLabelProperties TitleProps;
	TitleProps.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.95f));
	Ui()->DoLabel(&TitleTop, "TAS", 24.0f, TEXTALIGN_ML, TitleProps);
	// TAS rides its own beta track, apart from the Null client version - a small chip beside the
	// wordmark says so, in the same restrained style as the Null page's version tag (a faint neutral
	// pill with soft blue-white text), not a loud accent-on-accent badge.
	{
		const char *pTasVer = "v2.0";
		CUIRect VerChip;
		TitleTop.VSplitLeft(TextRender()->TextWidth(24.0f, "TAS") + 9.0f, nullptr, &VerChip);
		constexpr float TasVerSize = 10.0f;
		VerChip.w = TextRender()->TextWidth(TasVerSize, pTasVer) + 12.0f;
		VerChip.HMargin(std::max(0.0f, (TitleTop.h - (TasVerSize + 8.0f)) / 2.0f), &VerChip);
		VerChip.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.08f), IGraphics::CORNER_ALL, 4.0f);
		SLabelProperties VerProps;
		VerProps.SetColor(ColorRGBA(0.82f, 0.90f, 1.0f, 0.72f));
		VerProps.m_EnableWidthCheck = false;
		Ui()->DoLabel(&VerChip, pTasVer, TasVerSize, TEXTALIGN_MC, VerProps);
	}
	SLabelProperties SubProps;
	SubProps.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.45f));
	Ui()->DoLabel(&TitleSub, Localize("tool-assisted speedrun recorder"), BLURB_SIZE, TEXTALIGN_ML, SubProps);

	char aState[96];
	switch(Tas.State())
	{
	case CNullTas::STATE_RECORDING: str_format(aState, sizeof(aState), Localize("recording · %d frames"), Tas.Length()); break;
	case CNullTas::STATE_ARMED: str_copy(aState, Localize("armed · walk to the green start"), sizeof(aState)); break;
	case CNullTas::STATE_EDIT: str_format(aState, sizeof(aState), Localize("editing · tick %d / %d"), Tas.Playhead(), Tas.Length()); break;
	case CNullTas::STATE_PLAYING: str_format(aState, sizeof(aState), Localize("playing · %d / %d"), Tas.Playhead(), Tas.Length()); break;
	case CNullTas::STATE_PAUSED: str_format(aState, sizeof(aState), Localize("paused · %d / %d"), Tas.Playhead(), Tas.Length()); break;
	default:
		if(Tas.HasData())
			str_format(aState, sizeof(aState), Localize("ready · %d frames"), Tas.Length());
		else
			str_copy(aState, Localize("empty"), sizeof(aState));
		break;
	}
	SLabelProperties ReadoutProps;
	ReadoutProps.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.6f));
	Ui()->DoLabel(&Readout, aState, 13.0f, TEXTALIGN_MR, ReadoutProps);

	// ---- page tabs, in the Null page's own style: plain labels with an animated accent marker ----
	MainView.HSplitTop(MARGIN, nullptr, &MainView);
	CUIRect TabBar, TabRule;
	MainView.HSplitTop(TAB_HEIGHT, &TabBar, &MainView);
	MainView.HSplitTop(TAB_RULE_HEIGHT, &TabRule, &MainView);
	MainView.HSplitTop(MARGIN, nullptr, &MainView);

	static int s_Page = 0;
	constexpr int NUM_TAS_PAGES = 3;
	const char *apPages[NUM_TAS_PAGES] = {Localize("Play"), Localize("Editor"), Localize("Keys")};
	const float Ease = std::clamp(Client()->RenderFrameTime() * 16.0f, 0.0f, 1.0f);

	TabRule.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.10f), IGraphics::CORNER_NONE, 0.0f);
	static CButtonContainer s_aTabButtons[NUM_TAS_PAGES];
	CUIRect Tabs = TabBar;
	CUIRect aTabRects[NUM_TAS_PAGES];
	const float TabWidth = Tabs.w / NUM_TAS_PAGES;
	for(int Page = 0; Page < NUM_TAS_PAGES; Page++)
	{
		Tabs.VSplitLeft(TabWidth, &aTabRects[Page], &Tabs);
		CUIRect Tab = aTabRects[Page];
		if(Ui()->DoButtonLogic(&s_aTabButtons[Page], 0, &Tab, BUTTONFLAG_LEFT))
			s_Page = Page;
		const bool Active = s_Page == Page;
		const bool Hot = Ui()->HotItem() == &s_aTabButtons[Page];
		if(Hot && !Active)
			Tab.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.06f), IGraphics::CORNER_T, 6.0f);
		SLabelProperties Props;
		Props.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, Active ? 1.0f : (Hot ? 0.8f : 0.5f)));
		Ui()->DoLabel(&Tab, apPages[Page], 14.0f, TEXTALIGN_MC, Props);
	}
	static float s_MarkerX = -1.0f, s_MarkerW = 0.0f;
	if(s_MarkerX < 0.0f)
	{
		s_MarkerX = aTabRects[s_Page].x;
		s_MarkerW = aTabRects[s_Page].w;
	}
	s_MarkerX += (aTabRects[s_Page].x - s_MarkerX) * Ease;
	s_MarkerW += (aTabRects[s_Page].w - s_MarkerW) * Ease;
	Graphics()->TextureClear();
	Graphics()->QuadsBegin();
	{
		const ColorRGBA MarkL = Style.Accent(0.15f);
		const ColorRGBA MarkR = Style.Accent(0.85f);
		Graphics()->SetColor4(MarkL, MarkR, MarkL, MarkR);
		const IGraphics::CQuadItem Marker(s_MarkerX + s_MarkerW * 0.12f, TabRule.y, s_MarkerW * 0.76f, TabRule.h);
		Graphics()->QuadsDrawTL(&Marker, 1);
	}
	Graphics()->QuadsEnd();

	// ---- body: a comfortable width, split down the middle where it helps ----
	CUIRect Body;
	MainView.VMargin(std::max(0.0f, (MainView.w - COLUMN_WIDTH) / 2.0f), &Body);

	SLabelProperties NameProps;
	NameProps.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.9f));

	// A row's tooltip is its config variable's own description, shown when the mouse rests on it,
	// so every setting explains itself.
	const auto Explain = [&](const char *pName) -> const char * {
		if(pName == nullptr)
			return nullptr;
		const IConsole::ICommandInfo *pInfo = Console()->GetCommandInfo(pName, CFGFLAG_CLIENT, false);
		return pInfo != nullptr ? NullConfigHelp(pName, pInfo->Help()) : nullptr;
	};
	// Column-aware helpers so each page reads as a clean stack of rows.
	const auto Section = [&](CUIRect *pView, const char *pLabel) {
		CUIRect H, Rule;
		pView->HSplitTop(15.0f, &H, pView);
		SLabelProperties P;
		P.SetColor(ColorRGBA(0.55f, 0.85f, 1.0f, 0.9f));
		Ui()->DoLabel(&H, pLabel, 13.0f, TEXTALIGN_ML, P);
		pView->HSplitTop(2.0f, &Rule, pView);
		Style.Rule(Rule);
		pView->HSplitTop(LINE_SPACING, nullptr, pView);
	};
	const auto CheckBox = [&](CUIRect *pView, int *pValue, const char *pName, const char *pLabel) {
		CUIRect B;
		pView->HSplitTop(LINE_SIZE, &B, pView);
		pView->HSplitTop(LINE_SPACING, nullptr, pView);
		if(DoButton_CheckBox(pValue, pLabel, *pValue, &B))
			*pValue ^= 1;
		if(const char *pHelp = Explain(pName))
			Ui()->DoToolTip(pValue, &B, pHelp, 260.0f);
	};
	const auto Slider = [&](CUIRect *pView, int *pValue, const char *pName, const char *pLabel, int Min, int Max, const char *pSuffix) {
		CUIRect B;
		pView->HSplitTop(LINE_SIZE, &B, pView);
		pView->HSplitTop(LINE_SPACING, nullptr, pView);
		Ui()->DoScrollbarOption(pValue, pValue, &B, pLabel, Min, Max, &CUi::ms_LinearScrollbarScale, 0u, pSuffix);
		if(const char *pHelp = Explain(pName))
			Ui()->DoToolTip(pValue, &B, pHelp, 260.0f);
	};
	static CButtonContainer s_aBindR[12], s_aBindC[12];
	int BindIdx = 0;
	const auto BindRow = [&](CUIRect *pView, int *pKey, const char *pLabel) {
		CUIRect R, L, Reader;
		pView->HSplitTop(24.0f, &R, pView);
		pView->HSplitTop(LINE_SPACING, nullptr, pView);
		R.VSplitRight(96.0f, &L, &Reader);
		Ui()->DoLabel(&L, pLabel, 13.0f, TEXTALIGN_ML, NameProps);
		const CBindSlot Cur(*pKey, KeyModifier::NONE);
		const int Idx = std::min(BindIdx++, 11);
		const CKeyBinder::CKeyReaderResult Res = GameClient()->m_KeyBinder.DoKeyReader(&s_aBindR[Idx], &s_aBindC[Idx], &Reader, Cur, false);
		if(!Res.m_Aborted && !(Res.m_Bind == Cur))
			*pKey = Res.m_Bind.m_Key;
	};

	if(s_Page == 0) // ------------------------------------------ Play & files --
	{
		// Controls up top, the saved runs right below them - Play and Files share one screen now, so a
		// run is picked and played without hopping tabs.
		CUIRect Top, Left, Right;
		Body.HSplitTop(126.0f, &Top, &Body);
		Body.HSplitTop(MARGIN, nullptr, &Body);
		Top.VSplitMid(&Left, &Right, MARGIN);

		Section(&Left, Localize("Record & play"));
		int TransportIndex = 0;
		CUIRect TransportRow;
		const auto Transport = [&](CButtonContainer *pId, const char *pLabel, bool Active, CUIRect *pCol) -> bool {
			CUIRect B;
			if(TransportIndex % 2 == 0)
			{
				pCol->HSplitTop(28.0f, &TransportRow, pCol);
				pCol->HSplitTop(MARGIN * 0.6f, nullptr, pCol);
			}
			CUIRect A, Other;
			TransportRow.VSplitMid(&A, &Other, 6.0f);
			B = TransportIndex % 2 == 0 ? A : Other;
			if(TransportIndex == 4)
				B = TransportRow;
			TransportIndex++;
			return DoButton_Menu(pId, pLabel, Active, &B);
		};
		static CButtonContainer s_Record, s_Play, s_Pause, s_Clear, s_Edit;
		const bool Running = Tas.State() == CNullTas::STATE_PLAYING || Tas.State() == CNullTas::STATE_ARMED || Tas.State() == CNullTas::STATE_PAUSED;
		if(Transport(&s_Record, Tas.State() == CNullTas::STATE_RECORDING ? Localize("Stop recording") : Localize("Record"), Tas.State() == CNullTas::STATE_RECORDING, &Left))
			Tas.ToggleRecord();
		if(Transport(&s_Play, Running ? Localize("Stop") : Localize("Play"), Running, &Left))
			Tas.TogglePlay();
		if(Transport(&s_Pause, Localize("Pause"), Tas.State() == CNullTas::STATE_PAUSED, &Left))
			Tas.Pause();
		if(Transport(&s_Clear, Localize("Clear"), false, &Left))
			Tas.Clear();
		Left.HSplitTop(MARGIN * 0.4f, nullptr, &Left);
		if(Transport(&s_Edit, Tas.Editing() ? Localize("Close editor") : Localize("Open editor"), Tas.Editing(), &Left))
			Tas.ToggleEdit();

		Section(&Right, Localize("Playback"));
		CheckBox(&Right, &g_Config.m_NullFakeAim, "null_fake_aim", Localize("Fake aim while a TAS plays"));
		CheckBox(&Right, &g_Config.m_NullTasAutoReplay, "null_tas_auto_replay", Localize("Loop when it finishes"));
		CheckBox(&Right, &g_Config.m_NullTasOnFreeze, "null_tas_on_freeze", Localize("Restart if the tee freezes"));
		CheckBox(&Right, &g_Config.m_NullTasKill, "null_tas_kill", Localize("Send /kill after a run"));

		// ----- saved runs (was its own Files tab; folded in here) --------------------
		CUIRect Rule;
		Body.HSplitTop(2.0f, &Rule, &Body);
		Style.Rule(Rule);
		Body.HSplitTop(LINE_SPACING, nullptr, &Body);

		// Header row: "Saved runs (N)" on the left, then Name field + Save / Load / Folder. Folder
		// opens the exact directory the list scans, so a run copied from another PC is dropped straight
		// where it will show up (and removed there too) - the two things that were impossible before.
		CUIRect FRow, ListLabel, NameBox, SaveBtn, LoadBtn, FolderBtn;
		Body.HSplitTop(20.0f, &ListLabel, &Body);
		Body.HSplitTop(26.0f, &FRow, &Body);
		Body.HSplitTop(MARGIN, nullptr, &Body);
		static char s_aName[64] = "run";
		static CLineInput s_NameInput(s_aName, sizeof(s_aName));
		static CButtonContainer s_Save, s_Load, s_Folder;
		static bool s_SavesNeedRefresh = true;
		static uint64_t s_FilesRevision = 0;
		static std::vector<CNullTas::STasInfo> s_vInfos;
		constexpr float TasBtnW = 68.0f;
		FRow.VSplitRight(TasBtnW, &FRow, &FolderBtn);
		FRow.VSplitRight(MARGIN, &FRow, nullptr);
		FRow.VSplitRight(TasBtnW, &FRow, &LoadBtn);
		FRow.VSplitRight(MARGIN, &FRow, nullptr);
		FRow.VSplitRight(TasBtnW, &FRow, &SaveBtn);
		FRow.VSplitRight(MARGIN, &FRow, nullptr);
		NameBox = FRow;
		NameBox.VSplitRight(MARGIN, &NameBox, nullptr);
		char aCount[48];
		str_format(aCount, sizeof(aCount), Localize("Saved runs (%d)"), (int)s_vInfos.size());
		Ui()->DoLabel(&ListLabel, aCount, 13.0f, TEXTALIGN_ML, NameProps);
		Style.Surface(NameBox, 0.06f);
		Ui()->DoEditBox(&s_NameInput, &NameBox, 12.0f);
		if(DoButton_Menu(&s_Save, Localize("Save"), 0, &SaveBtn))
		{
			Tas.Save(s_aName);
			s_SavesNeedRefresh = true;
		}
		if(DoButton_Menu(&s_Load, Localize("Load"), 0, &LoadBtn))
		{
			if(Tas.Editing())
				Tas.ToggleEdit();
			else
				Tas.Load(s_aName);
		}
		if(DoButton_Menu(&s_Folder, Localize("Folder"), 0, &FolderBtn))
		{
			Tas.OpenFolder();
			s_SavesNeedRefresh = true; // rescan on return, so a hand-dropped run shows at once
		}
		CUIRect SearchRow, SearchBox, SearchButton, RefreshButton;
		Body.HSplitTop(26.0f, &SearchRow, &Body);
		Body.HSplitTop(MARGIN, nullptr, &Body);
		SearchRow.VSplitRight(80.0f, &SearchRow, &RefreshButton);
		SearchRow.VSplitRight(MARGIN, &SearchRow, nullptr);
		SearchRow.VSplitRight(70.0f, &SearchBox, &SearchButton);
		static char s_aSearch[64] = "";
		static CLineInput s_SearchInput(s_aSearch, sizeof(s_aSearch));
		static CButtonContainer s_SearchButton, s_RefreshButton;
		Ui()->DoEditBox(&s_SearchInput, &SearchBox, 12.0f);
		if(DoButton_Menu(&s_SearchButton, Localize("Search"), 0, &SearchButton))
			Ui()->SetActiveItem(&s_SearchInput);
		if(DoButton_Menu(&s_RefreshButton, Localize("Refresh"), 0, &RefreshButton))
			s_SavesNeedRefresh = true;

		if(s_SavesNeedRefresh || s_FilesRevision != Tas.FilesRevision())
		{
			Tas.CollectSaveInfos(s_vInfos);
			s_SavesNeedRefresh = false;
			s_FilesRevision = Tas.FilesRevision();
		}

		static CScrollRegion s_SaveScroll;
		CScrollRegionParams SaveScrollParams;
		SaveScrollParams.m_ScrollUnit = 81.0f;
		s_SaveScroll.Begin(&Body, &SaveScrollParams);
		const int Rows = (int)s_vInfos.size();
		static std::vector<CButtonContainer> s_aLoadRow, s_aDelRow;
		s_aLoadRow.resize(Rows);
		s_aDelRow.resize(Rows);
		for(int Group = 0; Group < 2; ++Group)
		{
			const bool HasGroup = std::any_of(s_vInfos.begin(), s_vInfos.end(), [&](const auto &Info) {
				return CNullTas::IsAutosave(Info.m_aName) == (Group == 1) && (!s_aSearch[0] || str_utf8_find_nocase(Info.m_aName, s_aSearch));
			});
			if(!HasGroup)
				continue;
			CUIRect GroupLabel;
			Body.HSplitTop(Group == 1 ? 14.0f : 4.0f, nullptr, &Body);
			Body.HSplitTop(22.0f, &GroupLabel, &Body);
			if(s_SaveScroll.AddRect(GroupLabel))
				Ui()->DoLabel(&GroupLabel, Localize(Group == 1 ? "Automatic recovery" : "Saved runs"), 13.0f, TEXTALIGN_ML, NameProps);
			for(int i = 0; i < Rows; i++)
			{
			const CNullTas::STasInfo &Info = s_vInfos[i];
			if(CNullTas::IsAutosave(Info.m_aName) != (Group == 1) || (s_aSearch[0] && !str_utf8_find_nocase(Info.m_aName, s_aSearch)))
				continue;
			CUIRect RowR, NameBtn, Meta, Chips, DelBtn;
			Body.HSplitTop(24.0f, &RowR, &Body);
			Body.HSplitTop(3.0f, nullptr, &Body);
			if(!s_SaveScroll.AddRect(RowR))
				continue;
			RowR.VSplitRight(52.0f, &RowR, &DelBtn);
			RowR.VSplitRight(MARGIN, &RowR, nullptr);
			RowR.VSplitRight(90.0f, &RowR, &Chips);
			RowR.VSplitRight(150.0f, &NameBtn, &Meta);

			const bool Loaded = Tas.LoadedName()[0] != '\0' && str_comp(Info.m_aName, Tas.LoadedName()) == 0;
			if(DoButton_Menu(&s_aLoadRow[i], Info.m_aName, Loaded, &NameBtn))
			{
				str_copy(s_aName, Info.m_aName, sizeof(s_aName));
				if(Tas.Editing())
					Tas.ToggleEdit();
				else
					Tas.Load(s_aName);
			}
			char aMeta[48];
			str_format(aMeta, sizeof(aMeta), Localize("%.2fs · %d f"), Info.m_Seconds, Info.m_Frames);
			SLabelProperties MetaProps;
			MetaProps.SetColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.6f));
			CUIRect TimeMeta, FinishMeta;
			Meta.HSplitMid(&TimeMeta, &FinishMeta);
			Ui()->DoLabel(&TimeMeta, aMeta, 10.0f, TEXTALIGN_ML, MetaProps);
			if(Info.m_FinishFrame >= 0)
			{
				char aFin[48];
				str_format(aFin, sizeof(aFin), Localize("finish %.2fs"), Info.m_FinishSeconds);
				SLabelProperties FinProps;
				FinProps.SetColor(Style.Accent(0.95f));
				Ui()->DoLabel(&FinishMeta, aFin, 10.0f, TEXTALIGN_ML, FinProps);
			}

			float cx = Chips.x;
			const float Sh = 11.0f;
			const float cy = Chips.y + Chips.h / 2.0f;
			const float ChipsRight = Chips.x + Chips.w;
			for(int w = 0; w < NUM_WEAPONS; w++)
			{
				if(!(Info.m_WeaponMask & (1 << w)) || w == WEAPON_NINJA)
					continue;
				float ScaleX, ScaleY;
				Graphics()->GetSpriteScale(g_pData->m_Weapons.m_aId[w].m_pSpriteBody, ScaleX, ScaleY);
				const float Sw = Sh * ScaleX / ScaleY;
				// Clipped to the chip strip, or a run carrying several weapons spills its icons over
				// the Delete button to the right - the "sil butonu silahın üstünde" bug.
				if(cx + Sw > ChipsRight)
					break;
				Graphics()->TextureSet(GameClient()->m_GameSkin.m_aSpriteWeapons[w]);
				Graphics()->QuadsBegin();
				Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
				IGraphics::CQuadItem QuadItem(cx + Sw / 2.0f, cy, Sw, Sh);
				Graphics()->QuadsDraw(&QuadItem, 1);
				Graphics()->QuadsEnd();
				cx += Sw + 5.0f;
			}

			if(DoButton_Menu(&s_aDelRow[i], Localize("Delete"), 0, &DelBtn))
			{
				Tas.DeleteSave(Info.m_aName);
				s_SavesNeedRefresh = true;
			}
			}
		}
		s_SaveScroll.End();
	}
	else if(s_Page == 1) // -------------------------------------------- Editor --
	{
		CUIRect Left, Right;
		Body.VSplitMid(&Left, &Right, MARGIN);

		Section(&Left, Localize("Lines · what to draw"));
		CheckBox(&Left, &g_Config.m_NullTasDrawPath, "null_tas_draw_path", Localize("Route on the map"));
		CheckBox(&Left, &g_Config.m_NullTasFirePreview, "null_tas_fire_preview", Localize("Look-ahead (drift + fire)"));
		CheckBox(&Left, &g_Config.m_NullTasHookPreview, "null_tas_hook_preview", Localize("Hook preview"));
		CheckBox(&Left, &g_Config.m_NullTasWeaponLaser, "null_tas_weapon_laser", Localize("Weapon laser (always on)"));
		CheckBox(&Left, &g_Config.m_NullTasPredictFire, "null_tas_predict_fire", Localize("Predict fire in the look-ahead"));
		CheckBox(&Left, &g_Config.m_NullTasEndRing, "null_tas_end_ring", Localize("Orange ring at the run's end"));

		Section(&Right, Localize("Timing · how it moves"));
		Slider(&Right, &g_Config.m_NullTasTps, "null_tas_tps", Localize("Speed"), 1, 50, Localize(" tps"));
		Slider(&Right, &g_Config.m_NullTasCoast, "null_tas_coast", Localize("Coast"), 0, 200, Localize(" ticks"));
		Slider(&Right, &g_Config.m_NullTasPreviewLen, "null_tas_preview_len", Localize("Reach"), 10, 150, Localize(" ticks"));
		Slider(&Right, &g_Config.m_NullTasFreezeRewindTicks, "null_tas_freeze_rewind_ticks", Localize("Rewind"), 1, 200, Localize(" ticks"));
		CheckBox(&Right, &g_Config.m_NullTasFreezeRewind, "null_tas_freeze_rewind", Localize("Auto-rewind on freeze"));
		CheckBox(&Right, &g_Config.m_NullTasAllWeapons, "null_tas_all_weapons", Localize("Give the sandbox all weapons"));
	}
	else // ------------------------------------------------------------- Keys --
	{
		CUIRect Left, Right;
		Body.VSplitMid(&Left, &Right, MARGIN);

		Section(&Left, Localize("Editor keys"));
		BindRow(&Left, &g_Config.m_NullTasKeyMenu, Localize("Control menu"));
		BindRow(&Left, &g_Config.m_NullTasKeyFlow, Localize("Keep flowing (hold)"));
		BindRow(&Left, &g_Config.m_NullTasKeySeekBack, Localize("Seek back"));
		BindRow(&Left, &g_Config.m_NullTasKeySeekFwd, Localize("Seek forward"));
		BindRow(&Left, &g_Config.m_NullTasKeyLaser, Localize("Weapon laser (hold)"));

		Section(&Right, Localize("More keys"));
		BindRow(&Right, &g_Config.m_NullTasKeySpeedUp, Localize("Speed up"));
		BindRow(&Right, &g_Config.m_NullTasKeySpeedDown, Localize("Speed down"));
		BindRow(&Right, &g_Config.m_NullTasKeyBoost, Localize("Boost aim assist"));
		BindRow(&Right, &g_Config.m_NullBindTas, Localize("Play / stop (on server)"));
	}
}

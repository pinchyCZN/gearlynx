/*
 * Gearlynx - Lynx Emulator
 * GOZ level select - poke dock $87 + password HUD so exit loads that stage.
 *
 * Guest: FUN_0d79 stashes idx in $87 and unpacks name to $78..$7B -> $74..$77.
 * Exit dock: $2F/$84 <- $87 then load_stage(). Double-click applies the poke;
 * with "Start now" ticked it starts the stage at once instead
 * (goz_agent/gui_goz_ship.cpp).
 */

#define GUI_DEBUG_GOZ_LEVEL_IMPORT
#include "gui_debug_goz_level.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "gearlynx.h"
#include "gui.h"
#include "config.h"
#include "emu.h"
#include "goz_agent/gui_goz_ship.h"

#include <stdio.h>

/* Password table from game_notes.txt - NULL name = unset (skip). */
struct GozLevelEntry
{
    const char* name; /* 4-letter password, or NULL if invalid */
    u8 table0;
    u8 table1;
};

static const GozLevelEntry s_goz_levels[] = {
    { NULL,  0xBB, 0xBB }, /*  0 */
    { NULL,  0xBB, 0xBB }, /*  1 */
    { NULL,  0xBB, 0xBB }, /*  2 */
    { NULL,  0xBB, 0xBB }, /*  3 */
    { "BASE", 0x10, 0x62 }, /*  4 */
    { NULL,  0xBB, 0xBB }, /*  5 */
    { "ZORT", 0xA4, 0x57 }, /*  6 */
    { "STAR", 0x67, 0x05 }, /*  7 */
    { "NERB", 0x32, 0x51 }, /*  8 */
    { "TREY", 0x75, 0x29 }, /*  9 */
    { "BRAN", 0x15, 0x03 }, /* 10 */
    { "RAZE", 0x50, 0xA2 }, /* 11 */
    { "ROXX", 0x54, 0x88 }, /* 12 */
    { "YARB", 0x90, 0x51 }, /* 13 */
    { "BETA", 0x12, 0x70 }, /* 14 */
    { "ANEX", 0x03, 0x28 }, /* 15 */
    { "BYTE", 0x19, 0x72 }, /* 16 */
    { "XTNT", 0x87, 0x37 }, /* 17 */
    { "TENT", 0x72, 0x37 }, /* 18 */
    { "BOXX", 0x14, 0x88 }, /* 19 */
    { "STAB", 0x67, 0x01 }, /* 20 */
    { "STYX", 0x67, 0x98 }, /* 21 */
    { "NEST", 0x32, 0x67 }, /* 22 */
    { "NEXA", 0x32, 0x80 }, /* 23 */
    { "ZEBA", 0xA2, 0x10 }, /* 24 */
    { "SEBB", 0x62, 0x11 }, /* 25 */
    { "ROXY", 0x54, 0x89 }, /* 26 */
    { "SZZZ", 0x6A, 0xAA }, /* 27 */
    { "TRAX", 0x75, 0x08 }, /* 28 */
    { "EBYX", 0x21, 0x98 }, /* 29 */
    { "TRYX", 0x75, 0x98 }, /* 30 */
    { "RATT", 0x50, 0x77 }, /* 31 */
    { "ZAXX", 0xA0, 0x88 }, /* 32 */
    { "SNEX", 0x63, 0x28 }, /* 33 */
    { "TERA", 0x72, 0x50 }, /* 34 */
    { "XRXS", 0x85, 0x86 }, /* 35 */
    { "EYES", 0x29, 0x26 }, /* 36 */
    { "YARR", 0x90, 0x55 }, /* 37 */
    { "NEAT", 0x32, 0x07 }, /* 38 */
    { "SRYX", 0x65, 0x98 }, /* 39 */
    { "ZYRB", 0xA9, 0x51 }, /* 40 */
    { "NYET", 0x39, 0x27 }, /* 41 */
    { "STAX", 0x67, 0x08 }, /* 42 */
    { "XRAY", 0x85, 0x09 }, /* 43 */
    { "NYXX", 0x39, 0x88 }, /* 44 */
    { "ZEST", 0xA2, 0x67 }, /* 45 */
    { "ZYBX", 0xA9, 0x18 }, /* 46 */
    { "BARE", 0x10, 0x52 }, /* 47 */
    { "BREX", 0x15, 0x28 }, /* 48 */
    { "BROT", 0x15, 0x47 }, /* 49 */
    { "SNAX", 0x63, 0x08 }, /* 50 */
    { "ZETA", 0xA2, 0x70 }, /* 51 */
    { "NEAR", 0x32, 0x05 }, /* 52 */
    { "BOTZ", 0x14, 0x7A }, /* 53 */
    { "STOB", 0x67, 0x41 }, /* 54 */
    { "????", 0xBB, 0xBB }, /* 55 TRYX secret (blank CODE) */
    { NULL,  0xBB, 0xBB }, /* 56 */
    { NULL,  0xBB, 0xBB }, /* 57 */
    { "SSSS", 0x66, 0x66 }, /* 58 */
};

static const int s_goz_level_count = (int)(sizeof(s_goz_levels) / sizeof(s_goz_levels[0]));

/*
 * Guest FUN_103c: table[idx*2], table[idx*2+1] -> $78..$7B reversed nibbles
 * ($78=lo1, $79=hi1, $7A=lo0, $7B=hi0), then dock copies to $74..$77 for HUD.
 */
static void goz_poke_level(Memory* memory, u8 index)
{
    if(!memory || index >= (u8)s_goz_level_count)
        return;
    if(!s_goz_levels[index].name)
        return;

    u8 b0 = s_goz_levels[index].table0;
    u8 b1 = s_goz_levels[index].table1;

    /* Prefer live $0FC6 if it matches a real password slot (not BB). */
    u8 ram0 = memory->Read(0x0FC6 + (u16)(index << 1));
    u8 ram1 = memory->Read(0x0FC6 + (u16)(index << 1) + 1);
    if(!(ram0 == 0xBB && ram1 == 0xBB))
    {
        b0 = ram0;
        b1 = ram1;
    }

    u8 n78 = (u8)(b1 & 0x0F);
    u8 n79 = (u8)(b1 >> 4);
    u8 n7a = (u8)(b0 & 0x0F);
    u8 n7b = (u8)(b0 >> 4);

    memory->Write<true>(0x87, index);
    memory->Write<true>(0x84, index);
    memory->Write<true>(0x80, index);

    memory->Write<true>(0x78, n78);
    memory->Write<true>(0x79, n79);
    memory->Write<true>(0x7A, n7a);
    memory->Write<true>(0x7B, n7b);

    memory->Write<true>(0x74, n78);
    memory->Write<true>(0x75, n79);
    memory->Write<true>(0x76, n7a);
    memory->Write<true>(0x77, n7b);
}

void gui_debug_window_goz_level(void)
{
    ImGuiWindow* mikey = ImGui::FindWindowByName("Mikey 65C02");
    if(mikey && mikey->WasActive)
    {
        ImGui::SetNextWindowPos(
            ImVec2(mikey->Pos.x, mikey->Pos.y + mikey->Size.y + 4.0f),
            ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(mikey->Size, ImGuiCond_FirstUseEver);
    }
    else
    {
        ImGui::SetNextWindowPos(ImVec2(3.0f, 450.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(200.0f, 380.0f), ImGuiCond_FirstUseEver);
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
    ImGui::Begin("GOZ level select", &config_debug.show_goz_level_select);

    GearlynxCore* core = emu_get_core();
    Memory* memory = core ? core->GetMemory() : NULL;

    u8 dock = memory ? memory->Read(0x62) : 0;
    u8 cur = memory ? memory->Read(0x87) : 0;
    if(dock != 0)
        ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.4f, 1.0f), "Docked ($62!=0)");
    else
        ImGui::TextColored(ImVec4(0.9f, 0.7f, 0.3f, 1.0f), "Not dock ($62==0)");
    ImGui::Text("Next stage $87 = $%02X", cur);
    ImGui::TextDisabled("Double-click to poke");
    static bool s_start_now = false;
    ImGui::Checkbox("Start now", &s_start_now);
    ImGui::Separator();

    ImGui::BeginChild("goz_level_list", ImVec2(0, 0), false);

    for(int i = 0; i < s_goz_level_count; i++)
    {
        if(!s_goz_levels[i].name)
            continue;

        char label[32];
        snprintf(label, sizeof(label), "%02d  %s", i, s_goz_levels[i].name);
        bool selected = (cur == (u8)i);

        if(ImGui::Selectable(label, selected, ImGuiSelectableFlags_AllowDoubleClick))
        {
            if(ImGui::IsMouseDoubleClicked(0) && memory)
            {
                char msg[64];
                if(s_start_now)
                {
                    const char* err = goz_ship_start_stage((u8)i);
                    if(err)
                        snprintf(msg, sizeof(msg), "GOZ level %s: not started - %s",
                            s_goz_levels[i].name, err);
                    else
                        snprintf(msg, sizeof(msg), "GOZ level %s ($%02X) - starting",
                            s_goz_levels[i].name, i);
                }
                else
                {
                    goz_poke_level(memory, (u8)i);
                    snprintf(msg, sizeof(msg), "GOZ level %s ($%02X) - exit dock to load",
                        s_goz_levels[i].name, i);
                }
                gui_set_status_message(msg, 3000);
            }
        }
        if(ImGui::IsItemHovered())
        {
            ImGui::BeginTooltip();
            ImGui::Text("%s  index %d ($%02X)", s_goz_levels[i].name, i, i);
            ImGui::Text("Pokes $87/$84/$80 and HUD $74..$77");
            if(dock == 0)
                ImGui::TextColored(ImVec4(0.9f, 0.7f, 0.3f, 1.0f),
                    "Load a dock savestate for the HUD update to show.");
            ImGui::EndTooltip();
        }
    }

    ImGui::EndChild();
    ImGui::End();
    ImGui::PopStyleVar();
}

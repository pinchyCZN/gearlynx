/*
 * The GOZ ship state window, and starting a stage directly.
 *
 * SHIP STATE. Apply writes the weapon flags $70-$73 (t$0C twin eye,
 * t$0D sonic beam, t$0E vertical laser, t$0F hunter), the damage stage
 * $67 (0 full ship, 1 shield lost, 2 shield and laser lost) and lives
 * $82. Lives and damage act at once; a weapon object is only spawned
 * by a stage load ($07C3). The fields load the game's values when the
 * window opens.
 *
 * START. The boot sequence is the entry: $0509 LDX #$FF / TXS, $050C
 * JSR $0765 (new game), $050F JSR $0C4B (menu), $0512 JSR $07C3 (load
 * stage $2F). goz_ship_start_stage NOPs out the menu call and sets
 * PC=$0509; at $0512, before that opcode is fetched, goz_ship_on_exec
 * puts the JSR back and writes the stage, its password digits and -
 * once Apply has been pressed - the ship state, so $07C3 loads the stage
 * with them. tools/goz_start.py does the same through the agent pipe.
 * It needs the Debug build's exec hook, and the game code at $0509,
 * which the cart loader puts there about 700 frames after power-on;
 * a start refused for either reason says why and changes nothing.
 */
#include <stdio.h>
#include <stdlib.h>

#include "imgui.h"
#include "../emu.h"
#include "../config.h"
#include "gui_goz_ship.h"

#define MENU_CALL  0x050F
#define START_PC   0x0509
#define LOAD_PC    0x0512
#define PW_TABLE   0x0FC6

static const char* s_weapon_name[4] = { "twin eye", "sonic beam", "vertical laser", "hunter" };

static bool s_weapon[4];
static char s_damage[4] = "0";
static char s_lives[4] = "4";
static int  s_drawn_frame = -2;

static bool s_applied;
static u8   s_ap_weapon[4];
static u8   s_ap_damage;
static u8   s_ap_lives;

static bool s_start_pending;
static u8   s_start_stage;
static u8   s_menu_bytes[3];

static Memory* memory_of_core(void)
{
	GearlynxCore* core = emu_get_core();

	return core ? core->GetMemory() : NULL;
}

static int parse(const char* text, int lo, int hi, int fallback)
{
	char* end;
	long  v = strtol(text, &end, 10);

	if (end == text || *end != 0 || v < lo || v > hi) {
		return fallback;
	}
	return (int)v;
}

static void load_from_game(Memory* memory)
{
	for (int i = 0; i < 4; i++) {
		s_weapon[i] = memory->Read(0x70 + i) != 0;
	}
	snprintf(s_damage, sizeof(s_damage), "%d", memory->Read(0x67));
	snprintf(s_lives, sizeof(s_lives), "%d", memory->Read(0x82));
}

static void write_ship(Memory* memory)
{
	for (int i = 0; i < 4; i++) {
		memory->Write<true>(0x70 + i, s_ap_weapon[i]);
	}
	memory->Write<true>(0x67, s_ap_damage);
	memory->Write<true>(0x82, s_ap_lives);
}

static void apply(Memory* memory)
{
	int damage = parse(s_damage, 0, 2, 0);
	int lives = parse(s_lives, 0, 9, 4);

	snprintf(s_damage, sizeof(s_damage), "%d", damage);
	snprintf(s_lives, sizeof(s_lives), "%d", lives);
	for (int i = 0; i < 4; i++) {
		s_ap_weapon[i] = s_weapon[i] ? 1 : 0;
	}
	s_ap_damage = (u8)damage;
	s_ap_lives = (u8)lives;
	s_applied = true;
	write_ship(memory);
}

void gui_goz_ship_window(void)
{
	Memory* memory = memory_of_core();
	int     frame = ImGui::GetFrameCount();

	if (memory && s_drawn_frame != frame - 1) {
		load_from_game(memory);
	}
	s_drawn_frame = frame;

	ImGui::SetNextWindowSize(ImVec2(180.0f, 0.0f), ImGuiCond_FirstUseEver);
	ImGui::Begin("GOZ ship state", &config_debug.show_goz_ship_state);
	for (int i = 0; i < 4; i++) {
		ImGui::Checkbox(s_weapon_name[i], &s_weapon[i]);
	}
	ImGui::SetNextItemWidth(32.0f);
	ImGui::InputText("ship state", s_damage, sizeof(s_damage), ImGuiInputTextFlags_CharsDecimal);
	ImGui::SetNextItemWidth(32.0f);
	ImGui::InputText("lives", s_lives, sizeof(s_lives), ImGuiInputTextFlags_CharsDecimal);
	if (ImGui::Button("Apply") && memory) {
		apply(memory);
	}
	ImGui::End();
}

const char* goz_ship_start_stage(u8 stage)
{
	static const u8 boot[12] = { 0xA2, 0xFF, 0x9A, 0x20, 0x65, 0x07, 0x20, 0x4B, 0x0C, 0x20, 0xC3, 0x07 };
	GearlynxCore* core = emu_get_core();
	Memory*       memory = memory_of_core();

#if !defined(GOZ_DEBUG_HOOK)
	return "needs the Debug build";
#endif
	if (!core || !memory) {
		return "no game loaded";
	}
	if (s_start_pending) {
		s_start_pending = false;
		for (int i = 0; i < 3; i++) {
			memory->Write<true>(MENU_CALL + i, s_menu_bytes[i]);
		}
	}
	for (int i = 0; i < 12; i++) {
		if (memory->Read(START_PC + i) != boot[i]) {
			return "game code not loaded yet";
		}
	}
	M6502::M6502_State* cpu = core->GetM6502()->GetState();

	for (int i = 0; i < 3; i++) {
		s_menu_bytes[i] = memory->Read(MENU_CALL + i);
		memory->Write<true>(MENU_CALL + i, 0xEA);
	}
	s_start_stage = stage;
	s_start_pending = true;
	cpu->S.SetValue(0xFF);
	cpu->P.SetValue((u8)(cpu->P.GetValue() & ~0x0C));
	cpu->PC.SetValue(START_PC);
	return NULL;
}

void goz_ship_on_exec(Memory* memory, u16 pc)
{
	if (!s_start_pending || pc != LOAD_PC) {
		return;
	}
	s_start_pending = false;
	for (int i = 0; i < 3; i++) {
		memory->Write<true>(MENU_CALL + i, s_menu_bytes[i]);
	}
	u8 st = s_start_stage;
	memory->Write<true>(0x2F, st);
	memory->Write<true>(0x80, st);
	memory->Write<true>(0x84, st);
	memory->Write<true>(0x87, st);

	u8 b0 = memory->Read(PW_TABLE + 2 * st);
	u8 b1 = memory->Read(PW_TABLE + 2 * st + 1);
	u8 digit[4] = { (u8)(b1 & 0x0F), (u8)(b1 >> 4), (u8)(b0 & 0x0F), (u8)(b0 >> 4) };

	for (int i = 0; i < 12; i++) {
		memory->Write<true>(0x74 + i, digit[i & 3]);
	}
	if (s_applied) {
		write_ship(memory);
	}
}

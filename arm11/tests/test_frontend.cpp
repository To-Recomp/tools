// SPDX-License-Identifier: GPL-3.0-or-later
// The front end model without a window: scripted input over time, the two-screen layout and its touch mapping, the controller state.
#include <cmath>
#include "arm11host/frontend.hpp"
#include "check.hpp"

using namespace arm11host;
using ctrhle::Input;
using ctrhle::key_bit;

namespace {

void test_script() {
    InputScript s;
    CHECK(s.empty());
    s.add_key(key_bit("A"), 1.0, 0.5);
    s.add_key(key_bit("UP"), 1.25, 1.0);
    s.add_stick(100, -50, 2.0, 1.0);
    s.add_stick(-156, 0, 2.5, 0.2);   // starts later: wins while both are held
    s.add_touch(10, 20, 3.0, 1.0);
    s.add_touch(400, 999, 3.5, 1.0);  // out of range: clamped to the bottom screen
    CHECK(!s.empty());
    CHECK_EQ(s.end(), 4.5);
    CHECK(s.at(0.99) == Input{});
    CHECK_EQ(s.at(1.0).buttons, key_bit("A"));
    CHECK_EQ(s.at(1.3).buttons, key_bit("A") | key_bit("UP"));
    CHECK_EQ(s.at(1.5).buttons, key_bit("UP"));  // 1.0 + 0.5: the end is exclusive
    CHECK_EQ(s.at(2.3).buttons, 0u);
    CHECK_EQ(s.at(2.1).circle_x, 100);
    CHECK_EQ(s.at(2.1).circle_y, -50);
    CHECK_EQ(s.at(2.6).circle_x, -156);
    CHECK_EQ(s.at(2.8).circle_x, 100);
    CHECK(!s.at(2.99).touching);
    CHECK(s.at(3.0).touching && s.at(3.0).touch_x == 10 && s.at(3.0).touch_y == 20);
    CHECK(s.at(3.6).touching && s.at(3.6).touch_x == 319 && s.at(3.6).touch_y == 239);
    CHECK(s.at(4.2).touching && s.at(4.2).touch_x == 319);
    CHECK(!s.at(4.5).touching);
    // a stick beyond the circle pad's range is held at the range
    InputScript big;
    big.add_stick(1000, -1000, 0, 1);
    CHECK_EQ(big.at(0.5).circle_x, ctrhle::kCirclePadMax);
    CHECK_EQ(big.at(0.5).circle_y, -ctrhle::kCirclePadMax);
}

void test_script_text() {
    InputScript s;
    std::string why;
    CHECK(s.parse("# a walk\npress A 1 0.5   # tap\nstick 100 -50 2 1\n\ntouch 10 20 3 1\npress start 5 0.1 every 2 until 9\n", why));
    CHECK_EQ(s.at(1.0).buttons, key_bit("A"));
    CHECK_EQ(s.at(2.5).circle_x, 100);
    CHECK_EQ(s.at(2.5).circle_y, -50);
    CHECK(s.at(3.5).touching && s.at(3.5).touch_x == 10 && s.at(3.5).touch_y == 20);
    // repeats at 5, 7, 9 (the start is before or at END), none at 11
    CHECK_EQ(s.at(5.05).buttons, key_bit("START"));
    CHECK_EQ(s.at(6.0).buttons, 0u);
    CHECK_EQ(s.at(7.05).buttons, key_bit("START"));
    CHECK_EQ(s.at(9.05).buttons, key_bit("START"));
    CHECK_EQ(s.at(11.05).buttons, 0u);
    CHECK_EQ(s.end(), 9.1);
    // frames: the title's own count, whatever the wall clock says
    InputScript f;
    CHECK(f.parse("press A 100f 5f every 50f until 200f\nstick 10 20 1 1\n", why));
    CHECK_EQ(f.at(0, 99).buttons, 0u);
    CHECK_EQ(f.at(1000, 100).buttons, key_bit("A"));  // seconds do not matter to an event in frames
    CHECK_EQ(f.at(0, 104).buttons, key_bit("A"));
    CHECK_EQ(f.at(0, 105).buttons, 0u);
    CHECK_EQ(f.at(0, 150).buttons, key_bit("A"));
    CHECK_EQ(f.at(0, 200).buttons, key_bit("A"));
    CHECK_EQ(f.at(0, 250).buttons, 0u);
    CHECK_EQ(f.at(1.5, 5000).circle_x, 10);  // and frames do not matter to one in seconds
    CHECK_EQ(f.end(), 2.0);
    CHECK_EQ(f.end_frames(), uint64_t(205));
    CHECK(!f.parse("press A 100f 5\n", why) && why.find("both") != std::string::npos);
    CHECK(!f.parse("press A 1 1 every 5f until 9\n", why));
    // a malformed line keeps nothing of the text and names the line
    InputScript bad;
    CHECK(bad.parse("press A 1 1\n", why));
    CHECK(!bad.parse("press A 2 1\nstick 1 2 3\n", why));
    CHECK(why.find("line 2") == 0);
    CHECK_EQ(bad.end(), 2.0);
    CHECK(!bad.parse("press Q 1 1\n", why) && why.find("unknown key") != std::string::npos);
    CHECK(!bad.parse("jump 1 1\n", why));
    CHECK(!bad.parse("press A x 1\n", why));
    CHECK(!bad.parse("press A 1 1 every 0 until 5\n", why));
    CHECK(!bad.parse("press A 1 1 every 1\n", why));
    CHECK(!bad.parse("press A -1 1\n", why));
}

void test_layout() {
    // exactly two stacked screens: scale 1, the bottom one centred under the top one
    ScreenLayout l = ScreenLayout::fit(400, 480);
    CHECK_EQ(l.scale, 1.0f);
    CHECK(l.top.x == 0 && l.top.y == 0 && l.top.w == 400 && l.top.h == 240);
    CHECK(l.bottom.x == 40 && l.bottom.y == 240 && l.bottom.w == 320 && l.bottom.h == 240);
    uint16_t x = 77, y = 77;
    CHECK(!l.touch_at(10, 100, false, x, y));  // on the top screen: no touch
    CHECK(x == 77);
    CHECK(l.touch_at(40, 240, false, x, y) && x == 0 && y == 0);
    CHECK(l.touch_at(359.9f, 479.9f, false, x, y) && x == 319 && y == 239);
    CHECK(!l.touch_at(360, 300, false, x, y));
    CHECK(l.touch_at(1000, 1000, true, x, y) && x == 319 && y == 239);  // clamped to the edge
    CHECK(l.touch_at(-5, 10, true, x, y) && x == 0 && y == 0);
    // a larger window: whole-number scale, centred
    l = ScreenLayout::fit(1000, 1000);
    CHECK_EQ(l.scale, 2.0f);
    CHECK(l.top.x == 100 && l.top.y == 20 && l.top.w == 800);
    CHECK(l.bottom.x == 180 && l.bottom.y == 500);
    CHECK(l.touch_at(180 + 160 * 2 + 1, 500 + 120 * 2 + 1, false, x, y) && x == 160 && y == 120);
    // a window smaller than the screens shrinks them
    l = ScreenLayout::fit(200, 600);
    CHECK_EQ(l.scale, 0.5f);
    CHECK_EQ(l.top.w, 200.0f);
    CHECK(l.touch_at(l.bottom.x + l.bottom.w / 2, l.bottom.y + l.bottom.h / 2, false, x, y) && x == 160 && y == 120);
}

void test_controller() {
    ControllerState c;
    CHECK(c.input() == Input{});
    c.set(Control::A, true);
    c.set(Control::Start, true);
    c.set(Control::ZR, true);
    CHECK_EQ(c.input().buttons, key_bit("A") | key_bit("START") | key_bit("ZR"));
    c.set(Control::A, false);
    CHECK_EQ(c.input().buttons, key_bit("START") | key_bit("ZR"));
    // the digital pad keys: full deflection, diagonals stay on the circle, opposite keys cancel
    c.set(Control::PadRight, true);
    CHECK_EQ(c.input().circle_x, ctrhle::kCirclePadMax);
    CHECK_EQ(c.input().circle_y, 0);
    c.set(Control::PadUp, true);
    CHECK(c.input().circle_x == 110 && c.input().circle_y == 110);  // 156 / sqrt 2
    c.set(Control::PadLeft, true);
    CHECK_EQ(c.input().circle_x, 0);
    CHECK_EQ(c.input().circle_y, ctrhle::kCirclePadMax);
    c.set(Control::PadLeft, false);
    c.set(Control::PadRight, false);
    c.set(Control::PadUp, false);
    c.set(Control::PadDown, true);
    CHECK_EQ(c.input().circle_y, -ctrhle::kCirclePadMax);
    c.set(Control::PadDown, false);
    // an analog stick: inside the dead zone nothing, full deflection full range, in between rescaled
    c.set_stick(0.1f, 0.1f);
    CHECK(c.input().circle_x == 0 && c.input().circle_y == 0);
    c.set_stick(1, 0);
    CHECK_EQ(c.input().circle_x, ctrhle::kCirclePadMax);
    c.set_stick(0, -1);
    CHECK_EQ(c.input().circle_y, -ctrhle::kCirclePadMax);
    c.set_stick(1, 1);  // the corner of the stick's square is clamped to the circle
    CHECK(c.input().circle_x == 110 && c.input().circle_y == 110);
    c.set_stick(0.575f, 0);  // halfway between the dead zone and the rim
    CHECK(c.input().circle_x >= 77 && c.input().circle_x <= 79);
    c.set(Control::PadLeft, true);  // a key takes over from the stick
    CHECK_EQ(c.input().circle_x, -ctrhle::kCirclePadMax);
    c.set_stick(0, 0);
    c.set(Control::PadLeft, false);
    // touch
    c.set_touch(true, 12, 34);
    CHECK(c.input().touching && c.input().touch_x == 12 && c.input().touch_y == 34);
    c.set_touch(false, 0, 0);
    CHECK(!c.input().touching);
}

void test_parse_when() {
    double v = -1;
    bool f = true;
    CHECK(parse_when("12.5", v, f) && v == 12.5 && !f);
    CHECK(parse_when("300f", v, f) && v == 300 && f);
    CHECK(parse_when("0f", v, f) && v == 0 && f);
    CHECK(!parse_when("", v, f));
    CHECK(!parse_when("f", v, f));
    CHECK(!parse_when("3x", v, f));
    CHECK(!parse_when("3ff", v, f));
    CHECK(!parse_when("nan", v, f));
}

void test_control_lines() {
    ControlCommand c;
    std::string err;
    CHECK(parse_control_line("", 5, 0, c, err) && c.kind == ControlCommand::Kind::None);
    CHECK(parse_control_line("  # a comment", 5, 0, c, err) && c.kind == ControlCommand::Kind::None);
    // an input line becomes a script line that starts a moment after `now`, and plays through InputScript
    CHECK(parse_control_line("press A 0.3  # tap", 10, 0, c, err));
    CHECK(c.kind == ControlCommand::Kind::Input && c.script_text == "press A 10.050 0.3");
    InputScript s;
    CHECK(s.parse(c.script_text, err));
    CHECK(s.at(10.0).buttons == 0 && (s.at(10.1).buttons & ctrhle::key_bit("A")) && s.at(10.4).buttons == 0);
    CHECK(parse_control_line("stick 156 -156 2", 0, 0, c, err) && c.script_text == "stick 156 -156 0.050 2");
    CHECK(parse_control_line("touch 160 208 0.4", 1.5, 0, c, err) && c.script_text == "touch 160 208 1.550 0.4");
    CHECK(s.parse(c.script_text, err) && s.at(1.6).touching && s.at(1.6).touch_x == 160 && s.at(1.6).touch_y == 208);
    // a duration in frames starts in frames: the same script line replays at any speed
    CHECK(parse_control_line("press A 27f", 9.5, 1000, c, err) && c.script_text == "press A 1003f 27f");
    CHECK(parse_control_line("stick 156 0 90f", 9.5, 0, c, err) && c.script_text == "stick 156 0 3f 90f");
    InputScript replay;
    CHECK(replay.parse("press A 1003f 27f", err));
    CHECK(!replay.at(9.5, 1002).buttons && replay.at(9.5, 1003).buttons && replay.at(500, 1029).buttons && !replay.at(500, 1030).buttons);
    CHECK(parse_control_line("shot /tmp/x.png", 0, 0, c, err) && c.kind == ControlCommand::Kind::Shot && c.file == "/tmp/x.png");
    CHECK(parse_control_line("stats", 0, 0, c, err) && c.kind == ControlCommand::Kind::Stats);
    CHECK(parse_control_line("quit", 0, 0, c, err) && c.kind == ControlCommand::Kind::Quit);
    CHECK(!parse_control_line("quit now", 0, 0, c, err));
    CHECK(parse_control_line("peek 0x08000000 4", 0, 0, c, err) && c.kind == ControlCommand::Kind::Peek && c.ref.addr == 0x08000000 && c.count == 4);
    CHECK(parse_control_line("poke 0x0830a0c4 0xdeadbeef # flag", 0, 0, c, err) && c.kind == ControlCommand::Kind::Poke && c.addr == 0x0830a0c4 && c.value == 0xdeadbeef);
    CHECK(parse_control_line("dump 0x08000000 4096 /tmp/m.bin", 0, 0, c, err) && c.kind == ControlCommand::Kind::Dump && c.count == 4096 && c.file == "/tmp/m.bin");
    CHECK(!parse_control_line("poke 0x08000000", 0, 0, c, err) && !parse_control_line("poke zz 1", 0, 0, c, err) && !parse_control_line("dump 0 16", 0, 0, c, err));
    CHECK(!parse_control_line("poke 0x100000000 1", 0, 0, c, err));
    CHECK(parse_control_line("play /tmp/walk.txt", 0, 0, c, err) && c.kind == ControlCommand::Kind::Play && c.file == "/tmp/walk.txt");
    CHECK(!parse_control_line("play", 0, 0, c, err));
    // `play` moves a script written in frames to start at the frame it is read: the start and the end of `every .. until ..`, not the duration or the period
    std::string shifted;
    CHECK(shift_script_frames("# walk\npress A 10f 4f\nstick 0 -156 20f 100f every 200f until 600f\ntouch 5 6 0f 9f\n", 1000, shifted, err));
    CHECK(shifted == "press A 1010f 4f \nstick 0 -156 1020f 100f every 200f until 1600f \ntouch 5 6 1000f 9f \n");
    InputScript moved;
    CHECK(moved.parse(shifted, err) && moved.at(0, 1010).buttons && !moved.at(0, 1009).buttons && !moved.at(0, 1014).buttons);
    CHECK(moved.at(0, 1020).circle_y != 0 && moved.at(0, 1130).circle_y == 0 && moved.at(0, 1230).circle_y != 0 && moved.at(0, 1430).circle_y != 0 && moved.at(0, 1630).circle_y == 0);
    CHECK(moved.at(0, 1000).touching && !moved.at(0, 1009).touching);
    CHECK(!shift_script_frames("press A 1.5 0.3\n", 0, shifted, err) && err.find("frames") != std::string::npos);
    CHECK(!shift_script_frames("wave 1f 2f\n", 0, shifted, err) && err.find("not a script line") != std::string::npos);
    // waits: a frame count, a guest word reached through a pointer, a timeout that can end the run
    CHECK(parse_control_line("wait 600f", 0, 0, c, err) && c.kind == ControlCommand::Kind::Wait && c.timeout == 600 && c.timeout_frames);
    CHECK(parse_control_line("wait 2.5", 0, 0, c, err) && c.timeout == 2.5 && !c.timeout_frames);
    CHECK(!parse_control_line("wait", 0, 0, c, err) && !parse_control_line("wait soon", 0, 0, c, err) && !parse_control_line("wait -3f", 0, 0, c, err));
    CHECK(parse_control_line("waitmem *0x4f5578+0x3dc 649 9000f quit  # Tataroo", 0, 0, c, err) && c.kind == ControlCommand::Kind::WaitMem);
    CHECK(c.ref.depth && c.ref.addr == 0x4f5578 && c.ref.offset[0] == 0x3dc && c.value == 649 && c.timeout == 9000 && c.timeout_frames && c.quit_on_timeout);
    CHECK(parse_control_line("waitmem 0x08550020 0x62 30", 0, 0, c, err) && !c.ref.depth && c.ref.addr == 0x08550020 && c.value == 0x62 && !c.timeout_frames && !c.quit_on_timeout);
    CHECK(!parse_control_line("waitmem 0x1 2", 0, 0, c, err) && !parse_control_line("waitmem 0x1 2 3f later", 0, 0, c, err) && !parse_control_line("waitmem zz 2 3f", 0, 0, c, err));
    // gate: a script played while words hold: equal and different conditions, at least one, each a word reference
    CHECK(parse_control_line("gate walk.txt *0x4f5578+0x3dc==0x139 0x2000!=1  # field, menu closed", 0, 0, c, err) && c.kind == ControlCommand::Kind::Gate && c.file == "walk.txt" && c.gate.size() == 2);
    CHECK(c.gate[0].ref.depth && c.gate[0].ref.offset[0] == 0x3dc && c.gate[0].value == 0x139 && c.gate[0].op == GateCond::Op::Eq && !c.gate[1].ref.depth && c.gate[1].value == 1 && c.gate[1].op == GateCond::Op::Ne);
    CHECK(!parse_control_line("gate walk.txt", 0, 0, c, err) && !parse_control_line("gate", 0, 0, c, err) && !parse_control_line("gate f.txt 0x10=3", 0, 0, c, err) && !parse_control_line("gate f.txt 0x10<fx", 0, 0, c, err) && !parse_control_line("gate f.txt 0x10==x", 0, 0, c, err) && !parse_control_line("gate f.txt ==3", 0, 0, c, err));
    // a gated script: its clock stands still (and nothing is held) while closed, runs from where it stopped when open again
    InputScript walk;
    CHECK(walk.parse("press A 10f 5f\nstick 0 -156 20f 30f\n", err));
    GatedScript gs(walk, 1000);
    CHECK(!gs.step(1005, false).buttons);                         // closed: the clock stays at 0
    CHECK(gs.step(1015, true).buttons && !gs.step(1020, true).buttons);  // open: local 10 (A held), local 15 (A released)
    CHECK(gs.step(1030, true).circle_y != 0);                     // local 25: the stick
    CHECK(gs.step(1035, false).circle_y == 0);                    // closed in the middle of the stick: released, the clock stops at 25
    CHECK(gs.step(1050, true).circle_y != 0);                     // open again: local 40, still inside the 20..50 stick
    CHECK(gs.step(1060, true).circle_y == 0);                     // local 50: the script is over
    std::function<bool(uint32_t, uint32_t&)> mem = [](uint32_t a, uint32_t& w) { return a == 0x10 ? (w = 7, true) : false; };
    c = ControlCommand{};
    CHECK(parse_control_line("gate f.txt 0x10==7 0x10!=3", 0, 0, c, err) && gate_open(c.gate, mem));
    CHECK(parse_control_line("gate f.txt 0x10==7 0x10==8", 0, 0, c, err) && !gate_open(c.gate, mem));
    CHECK(parse_control_line("gate f.txt 0x20==0", 0, 0, c, err) && !gate_open(c.gate, mem));  // unreadable: closed
    // orderings: unsigned integers, and floats (a position) with a negative bound; the word 0xC0A00000 is -5.0f, 0x40A00000 is 5.0f
    std::function<bool(uint32_t, uint32_t&)> fl = [](uint32_t a, uint32_t& w) { return a == 0x10 ? (w = 0xC0A00000u, true) : a == 0x14 ? (w = 0x40A00000u, true) : false; };
    CHECK(parse_control_line("gate f.txt 0x10>f-6.5 0x10<f-4 0x14>f0 0x14<f5.5", 0, 0, c, err) && c.gate.size() == 4 && gate_open(c.gate, fl));
    CHECK(parse_control_line("gate f.txt 0x10<f-5.5", 0, 0, c, err) && !gate_open(c.gate, fl));
    CHECK(parse_control_line("gate f.txt 0x10>0x7fffffff 0x14<0x7fffffff", 0, 0, c, err) && gate_open(c.gate, fl));  // as integers the negative float is the larger
    // steer: the line, and the pad that walks toward a point through the camera's matrix
    CHECK(parse_control_line("steer *0x4fcf7c+0xd8 *0x4fcf7c+0xe0 1200.5 -300 40 1800f 1 0 0 -1 quit", 0, 0, c, err) && c.kind == ControlCommand::Kind::Steer && c.ref.depth && c.ref.offset[0] == 0xd8 && c.ref2.offset[0] == 0xe0);
    CHECK(c.tx == 1200.5f && c.tz == -300 && c.radius == 40 && c.timeout == 1800 && c.timeout_frames && c.pad[3] == -1 && c.pad[0] == 1 && c.quit_on_timeout);
    CHECK(!parse_control_line("steer 0x1 0x2 3 4 5 600f 1 0 0", 0, 0, c, err) && !parse_control_line("steer 0x1 0x2 3 4 -5 600f 1 0 0 1", 0, 0, c, err) && !parse_control_line("steer 0x1 0x2 x 4 5 600f 1 0 0 1", 0, 0, c, err));
    CHECK(parse_control_line("steer 0x1 0x2 3 4 5 600f 1 0 0 1 *0x4f5578+0x3dc==0x139 quit", 0, 0, c, err) && c.gate.size() == 1 && c.gate[0].value == 0x139 && c.quit_on_timeout);
    CHECK(parse_control_line("steer 0x1 0x2 3 4 5 600f 1 0 0 1 0x10==1 while 0x50b3dc==3 0x4d0a1c==0", 0, 0, c, err) && c.gate.size() == 1 && c.hold.size() == 2 && c.hold[1].value == 0);
    CHECK(!parse_control_line("steer 0x1 0x2 3 4 5 600f 1 0 0 1 later", 0, 0, c, err));
    int px = 0, py = 0;
    const float id[4] = {1, 0, 0, 1}, flip[4] = {1, 0, 0, -1}, turn[4] = {0, 1, -1, 0};
    steer_pad(0, 0, 100, 0, id, px, py);
    CHECK(px == 156 && py == 0);                    // the identity: +x is the pad's right, +z its up
    steer_pad(0, 0, 0, 100, flip, px, py);
    CHECK(px == 0 && py == -156);                   // a camera that looks the other way: +z is the pad's down
    steer_pad(0, 0, 0, 100, turn, px, py);
    CHECK(px == 156 && py == 0);                    // a quarter turn: +z is the pad's right
    steer_pad(0, 0, 100, 100, id, px, py);
    CHECK(px == 110 && py == 110);                  // diagonals keep the full deflection
    steer_pad(5, 5, 5, 5, id, px, py);
    CHECK(px == 0 && py == 0);                      // there already
    // sidestep: moving on keeps the way to the point; 90 frames without 15 units turn the aim 70 degrees for 60 frames, the other way the next time
    {
        Sidestep sd;
        float ax = 0, az = 0;
        sd.update(0, 100, 0);
        for (uint64_t f = 1; f <= 200; f += 10) sd.update(f, 100 + 20.0f * f, 0);  // 20 units a frame: never stuck
        sd.aim(200, 4100, 0, 5000, 0, ax, az);
        CHECK(ax == 5000 && az == 0);
        Sidestep st;
        st.update(0, 0, 0);
        for (uint64_t f = 10; f < 90; f += 10) st.update(f, 2, 0);
        st.aim(89, 2, 0, 100, 0, ax, az);
        CHECK(ax == 100 && az == 0);                  // not yet
        st.update(90, 3, 0);
        st.aim(90, 3, 0, 103, 0, ax, az);
        CHECK(std::fabs((ax - 3) - 100 * std::cos(1.2217f)) < 0.01f && std::fabs(az + 100 * std::sin(1.2217f)) < 0.01f);  // aside, -70 degrees
        st.aim(149, 3, 0, 103, 0, ax, az);
        CHECK(az < -90);
        st.aim(150, 3, 0, 103, 0, ax, az);
        CHECK(ax == 103 && az == 0);                  // 60 frames later: toward the point again
        st.update(180, 3, 0);
        st.aim(200, 3, 0, 103, 0, ax, az);
        CHECK(az > 90);                               // stuck again: the other side
    }
    // clear: the played script's keys and stick are gone at once (a battle loop ends with the battle)
    CHECK(parse_control_line("clear", 0, 0, c, err) && c.kind == ControlCommand::Kind::Clear && !parse_control_line("clear now", 0, 0, c, err));
    InputScript loop;
    CHECK(loop.parse("press A 0f 10f every 20f until 100f\nstick 0 -156 0f 500f\n", err) && loop.at(0, 5).buttons && loop.at(0, 5).circle_y != 0);
    loop.clear();
    CHECK(loop.empty() && !loop.at(0, 5).buttons && loop.at(0, 5).circle_y == 0);
    CHECK(parse_control_line("speed 2.5", 0, 0, c, err) && c.kind == ControlCommand::Kind::Speed && c.speed == 2.5);
    CHECK(!parse_control_line("speed", 0, 0, c, err) && !parse_control_line("speed 0", 0, 0, c, err) && !parse_control_line("speed 17", 0, 0, c, err) && !parse_control_line("speed 3f", 0, 0, c, err));
    CHECK(parse_control_line("watch *0x4f5578+0x3dc", 0, 0, c, err) && c.kind == ControlCommand::Kind::Watch && c.ref.depth && c.ref.offset[0] == 0x3dc);
    CHECK(!parse_control_line("watch", 0, 0, c, err) && !parse_control_line("watch 0x10 0x20", 0, 0, c, err));
    CHECK(parse_control_line("peek *0x4f5578+0x3dc 2", 0, 0, c, err) && c.kind == ControlCommand::Kind::Peek && c.ref.depth && c.ref.offset[0] == 0x3dc && c.count == 2);
    CHECK(parse_control_line("peek 0x08000000 4", 0, 0, c, err) && !c.ref.depth && c.ref.addr == 0x08000000);
    CHECK(!parse_control_line("peek *0x10+ 2", 0, 0, c, err) && !parse_control_line("peek 0x10", 0, 0, c, err));
    // refusals say what is wrong and keep nothing
    CHECK(!parse_control_line("press A", 0, 0, c, err) && err.find("press KEY DURATION") != std::string::npos);
    CHECK(!parse_control_line("press NOPE 1", 0, 0, c, err));
    CHECK(!parse_control_line("touch 1 2", 0, 0, c, err));
    CHECK(!parse_control_line("shot", 0, 0, c, err));
    CHECK(!parse_control_line("jump 1", 0, 0, c, err) && err.find("unknown command") != std::string::npos);
    CHECK(!parse_control_line("press A 1 extra", 0, 0, c, err));
}

void test_word_waits() {
    // a guest with the state pointer at 0x1000 (-> object at 0x2000) whose field +0x10 changes as time goes on
    uint32_t field = 7;
    const auto read = [&](uint32_t a, uint32_t& v) {
        if (a == 0x1000) return v = 0x2000, true;
        if (a == 0x2010) return v = field, true;
        return false;
    };
    WordRef ref;
    CHECK(parse_word_ref("*0x1000+0x10", ref) && ref.depth == 1 && ref.addr == 0x1000 && ref.offset[0] == 0x10);
    CHECK(parse_word_ref("0x2010", ref) && !ref.depth);
    CHECK(parse_word_ref("*4096", ref) && ref.depth == 1 && ref.offset[0] == 0 && ref.addr == 4096);
    CHECK(parse_word_ref("**0x1000+0xc4+0x2a4", ref) && ref.depth == 2 && ref.offset[0] == 0xc4 && ref.offset[1] == 0x2a4 && word_ref_name(ref) == "**0x1000+0xc4+0x2a4");
    CHECK(!parse_word_ref("*0x10+1+2", ref) && !parse_word_ref("*****0x10", ref));
    CHECK(!parse_word_ref("", ref) && !parse_word_ref("*", ref) && !parse_word_ref("0x2010+4", ref) && !parse_word_ref("*0x10+x", ref) && !parse_word_ref("*0x10+4z", ref));
    uint32_t v = 0;
    parse_word_ref("*0x1000+0x10", ref);
    CHECK(read_word_ref(ref, read, v) && v == 7);
    parse_word_ref("*0x1004+0x10", ref);
    CHECK(!read_word_ref(ref, read, v));  // the pointer's own address is unmapped
    // two pointers deep: 0x1000 -> 0x2000, 0x2000+0x8 -> 0x3000, the word is at 0x3000+0x4; a null pointer on the way reads nothing
    uint32_t inner = 0x3000;
    const auto chain = [&](uint32_t a, uint32_t& w) {
        if (a == 0x1000) return w = 0x2000, true;
        if (a == 0x2008) return w = inner, true;
        if (a == 0x3004) return w = 42, true;
        return false;
    };
    parse_word_ref("**0x1000+0x8+0x4", ref);
    CHECK(read_word_ref(ref, chain, v) && v == 42);
    inner = 0;
    CHECK(!read_word_ref(ref, chain, v));
    // the word reaches its value after 3 polls: the wait returns true before the timeout
    parse_word_ref("*0x1000+0x10", ref);
    double t = 0;
    CHECK(wait_for_word(ref, 9, 100, read, [&] { return t; }, [&] { if (++t == 3) field = 9; }) && t == 3);
    // it never does: false once the timeout has passed, and not before
    t = 0;
    CHECK(!wait_for_word(ref, 5, 10, read, [&] { return t; }, [&] { t++; }) && t == 10);
    // an unreadable word never matches, a match at once needs no poll
    parse_word_ref("0x9999", ref);
    t = 0;
    CHECK(!wait_for_word(ref, 0, 4, read, [&] { return t; }, [&] { t++; }) && t == 4);
    parse_word_ref("0x2010", ref);
    CHECK(wait_for_word(ref, 9, 0, read, [&] { return t; }, [&] { t = 1e9; }) && t == 4);
}

void test_gpu_plan() {
    GpuMode m;
    CHECK(parse_gpu_mode("auto", m) && m == GpuMode::Auto);
    CHECK(parse_gpu_mode("software", m) && m == GpuMode::Software);
    CHECK(parse_gpu_mode("gl", m) && m == GpuMode::Gl);
    CHECK(!parse_gpu_mode("vulkan", m) && !parse_gpu_mode("", m) && !parse_gpu_mode("GL", m));
    // auto: OpenGL only with a window and SDL; otherwise software, with the reason
    GpuPlan p = plan_gpu(GpuMode::Auto, true, true);
    CHECK(p.try_gl && p.software_reason.empty());
    p = plan_gpu(GpuMode::Auto, false, true);
    CHECK(!p.try_gl && p.software_reason.find("no window") != std::string::npos);
    p = plan_gpu(GpuMode::Auto, true, false);
    CHECK(!p.try_gl && p.software_reason.find("SDL3") != std::string::npos);
    p = plan_gpu(GpuMode::Auto, false, false);
    CHECK(!p.try_gl && !p.software_reason.empty());
    // explicit: software never tries, gl always tries (a missing context is then the host's error), neither explains itself
    for (bool w : {false, true})
        for (bool sdl : {false, true}) {
            p = plan_gpu(GpuMode::Software, w, sdl);
            CHECK(!p.try_gl && p.software_reason.empty());
            p = plan_gpu(GpuMode::Gl, w, sdl);
            CHECK(p.try_gl && p.software_reason.empty());
        }
}

void test_speed_line() {
    // 600 vblanks (10 guest s) in 5 wall s with 300 display transfers: 30 fps, 2x real time, 60 pictures a second
    CHECK_EQ(speed_line(1200, 600, 300, 5.0), "[speed] guest 20.0 s: 30.0 fps, 2.00x real time, 60.0 pictures shown");
    // a title that drew nothing for the second: 0 pictures, and no division by zero when the clock stood still
    CHECK_EQ(speed_line(60, 0, 0, 1.0), "[speed] guest 1.0 s: 0.0 fps, 0.00x real time, 0.0 pictures shown");
}

}  // namespace

int main() {
    test_speed_line();
    test_gpu_plan();
    test_parse_when();
    test_control_lines();
    test_word_waits();
    test_script();
    test_script_text();
    test_layout();
    test_controller();
    return check_result();
}

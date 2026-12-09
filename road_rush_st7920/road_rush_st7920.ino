/*
 * ROAD RUSH - pseudo-3D car racing game
 * 128x64 ST7920 (U8g2) on ESP32
 *
 * Copyright (c) 2026 EMR Industries
 * Released under the MIT License - see the LICENSE file.
 *
 * Buttons (4-button array, left to right)
 *   BTN1  SENSOR_VN (GPIO39)  steer left  | menu: up
 *   BTN2  GPIO34              menu: down  | game over / end: back to menu | paused: quit to menu
 *   BTN3  GPIO35              menu: change / start | in game: pause / resume | game over: play again
 *   BTN4  GPIO32              steer right | menu: down
 *   BTN1 + BTN4 together      brake
 *
 * Milestones: every 10,000 points (up to 100,000) a different dinosaur appears
 * beside the road. At 100,000 the traffic clears, a volcano rises and the car
 * drives through the JURASSIC gate - the end of the game.
 *
 * Menu options (saved in flash): MAX SPEED 160/200/240/280 km/h,
 * TRAFFIC LOW/NORMAL/HIGH, LIVES 1/3/5, RESET BEST.
 *
 * The car accelerates by itself. Stay on the road (grass slows you down),
 * hold your line through curves (the car drifts outwards at speed) and
 * overtake the traffic without hitting it. Best score is saved in flash.
 *
 * Wiring:
 *   LCD VDD 5V | VSS GND | RS (CS) GPIO13 | R/W (data) GPIO15 | E (clock) GPIO14
 *   RST GPIO2 | PSB GND | BLA 5V (or a backlight switch on PIN_BACKLIGHT) | BLK GND
 *   Buttons: GPIO39, 34, 35 are input-only with no internal pull-ups -> use external
 *   10k pull-ups to 3V3, button to GND (pressed = LOW). GPIO32 also uses its internal pull-up.
 */

#include <Arduino.h>
#include <U8g2lib.h>
#include <SPI.h>
#include <Preferences.h>

// ---------------------------------------------------------------------------
// Pins
// ---------------------------------------------------------------------------
static const uint8_t PIN_LCD_SCLK  = 14;   // LCD E
static const uint8_t PIN_LCD_DATA  = 15;   // LCD R/W
static const uint8_t PIN_LCD_CS    = 13;   // LCD RS
static const uint8_t PIN_LCD_RST   = 2;    // LCD RST
static const int8_t  PIN_BACKLIGHT = 27;   // backlight switch; set to -1 if BLA is wired straight to 5V
static const uint8_t PIN_BTN1      = 39;   // SENSOR_VN - steer left
static const uint8_t PIN_BTN2      = 34;   // menu next / back
static const uint8_t PIN_BTN3      = 35;   // select / pause
static const uint8_t PIN_BTN4      = 32;   // steer right

static const uint8_t BACKLIGHT_ON_LEVEL = HIGH;  // LOW if the backlight switch is active-low
static const uint8_t BTN_PRESSED_LEVEL  = LOW;   // HIGH if your buttons read HIGH when pressed

U8G2_ST7920_128X64_F_SW_SPI u8g2(U8G2_R0, PIN_LCD_SCLK, PIN_LCD_DATA, PIN_LCD_CS, PIN_LCD_RST);
Preferences prefs;

// ---------------------------------------------------------------------------
// Types (kept above all functions: the Arduino IDE inserts function
// prototypes before the first function, so types must be defined first)
// ---------------------------------------------------------------------------
struct TrackSegment {
  float curve;    // curvature, + = bends right, - = bends left
  float length;   // world units
};

struct Traffic {
  float pos;      // distance along the track
  float lane;     // lateral position, -1..+1 = road edges
  float speed;    // world units per second
};

enum GameState : uint8_t { ST_MENU, ST_PLAY, ST_PAUSE, ST_CRASH, ST_GAMEOVER, ST_ENDING, ST_WIN };

struct DinoDef {          // one dinosaur sprite (32 px wide, side view facing right)
  const char* name;
  const char* const* rows;
  uint8_t h;
};

struct RoadDino {         // a dinosaur standing beside the road
  float  pos;             // track distance
  int8_t side;            // -1 = left of the road, +1 = right
  uint8_t idx;            // which dinosaur (0..9)
};

struct Button {           // one debounced push button
  uint8_t  pin;
  bool     stable;        // debounced "is pressed"
  bool     lastRaw;
  uint32_t lastChange;
  bool     pressedEdge;   // true for one loop after a press
};

// ---------------------------------------------------------------------------
// Tuning
// ---------------------------------------------------------------------------
static const int   W = 128, H = 64;
static const int   HUD_H       = 10;      // top bar
static const int   HORIZON     = 24;      // screen row of the horizon
static const float FOCAL       = 80.0f;   // projection: row offset = FOCAL / z
static const float ROAD_W      = 1.0f;    // half road width (world)
static const float STRIPE_LEN  = 4.0f;    // length of one rumble / dash stripe
static const float POST_GAP    = 14.0f;   // distance between roadside poles
static const float DRAW_DIST   = 75.0f;   // farthest traffic drawn

static const float KMH_PER_UNIT = 240.0f / 22.0f;   // speed display: 22 world units/s = 240 km/h
static const float ACCEL       = 5.0f;
static const float BRAKE       = 20.0f;
static const float OFFROAD_MAX = 7.0f;    // top speed on the grass
static const float STEER_RATE  = 1.7f;
static const float CENTRIFUGAL = 0.10f;   // outward drift in curves

static const int   CAR_BOTTOM  = 62;                              // player car bottom row
static const float PLAYER_Z    = FOCAL / (CAR_BOTTOM - HORIZON);  // depth of the player car
static const uint8_t MAX_TRAFFIC = 6;

// Menu options (index saved in flash)
static const uint16_t SPEED_OPTS_KMH[] = { 160, 200, 240, 280 };
static const uint8_t  TRAFFIC_OPTS[]   = { 2, 4, 6 };
static const char* const TRAFFIC_NAMES[] = { "LOW", "NORMAL", "HIGH" };
static const uint8_t  LIVES_OPTS[]     = { 1, 3, 5 };
static const uint8_t  N_SPEED = 4, N_TRAFFIC = 3, N_LIVES = 3;
enum MenuItem : uint8_t { MI_START, MI_SPEED, MI_TRAFFIC, MI_LIVES, MI_RESET, MI_COUNT };

// Track: loops forever
static const TrackSegment TRACK[] = {
  { 0.000f, 60 }, { 0.006f, 45 }, { 0.000f, 30 }, {-0.010f, 50 },
  { 0.000f, 35 }, { 0.012f, 35 }, { 0.004f, 40 }, { 0.000f, 50 },
  {-0.006f, 55 }, {-0.012f, 30 }, { 0.000f, 40 }, { 0.009f, 50 },
  {-0.004f, 40 }, { 0.000f, 30 },
};
static const int TRACK_N = sizeof(TRACK) / sizeof(TRACK[0]);

// Car sprite, rear view, 20x12.  '#' = black, '.' = white, ' ' = transparent
static const int CAR_W = 20, CAR_H = 12;
static const char* const CAR_SPRITE[CAR_H] = {
  "    ############    ",
  "   #............#   ",
  "  #..##########..#  ",
  "  #.#..........#.#  ",
  " ##.############.## ",
  "#..................#",
  "#.###..........###.#",
  "#.###..######..###.#",
  "#..................#",
  "####################",
  " ####          #### ",
  " ####          #### ",
};


// Dinosaurs, 32 px wide, side view facing right (mirrored on the right side of the road).
// '#' = black, '.' = white, ' ' = transparent.  Designs: tools/dinos.py -> docs/dinosaurs.png
static const int DINO_W = 32;
// VELOCIRAPTOR: appears at 10000 points
static const char* const DINO_VELOCIRAPTOR[18] = {
  "                          ####  ",
  "                         ###### ",
  "                         #.#####",
  "                         ####...",
  "                        ####    ",
  "                       ####     ",
  "                      #####     ",
  "##                  ######      ",
  " ####             ########      ",
  "   ######################       ",
  "      ###################       ",
  "         ##############   #     ",
  "          ############  ##      ",
  "           ###    ###  #        ",
  "            ##     ##           ",
  "            ##     ###          ",
  "           ##       ##          ",
  "          ###       ###         ",
};
// STEGOSAURUS: appears at 20000 points
static const char* const DINO_STEGOSAURUS[14] = {
  "              #     #           ",
  "         #   ###   ###   #      ",
  "        ### ##### ##### ###     ",
  "       ####################     ",
  "      ######################    ",
  "#    ########################   ",
  " ## ##########################  ",
  "  #############################.",
  "    ##########################  ",
  "       ####################     ",
  "        ###  ###    ###  ###    ",
  "        ###  ###    ###  ###    ",
  "        ###  ###    ###  ###    ",
  "       ####  ####  ####  ####   ",
};
// TRICERATOPS: appears at 30000 points
static const char* const DINO_TRICERATOPS[13] = {
  "                   #####        ",
  "                 ########       ",
  "                ##########    ##",
  "                #########  ###  ",
  "       ######### ###########    ",
  "    ##############.##########   ",
  "  ###########################.##",
  "#############################   ",
  "   ######################       ",
  "    ####   ####   ####          ",
  "    ####   ####   ####          ",
  "    ####   ####   ####          ",
  "   #####  #####  #####          ",
};
// ANKYLOSAURUS: appears at 40000 points
static const char* const DINO_ANKYLOSAURUS[11] = {
  "         # # # # # # # #        ",
  "       ####################     ",
  "      #.#.#.#.#.#.#.#.#.###     ",
  "     #########################  ",
  "###  ##########################.",
  "#### ########################## ",
  "#############################   ",
  "###      ###################    ",
  "          ####   ####   ###     ",
  "          ####   ####   ###     ",
  "         #####  #####  ####     ",
};
// PARASAUROLOPHUS: appears at 50000 points
static const char* const DINO_PARASAUROLOPHUS[17] = {
  "              ####              ",
  "                 ######         ",
  "                   ######       ",
  "                    #.######    ",
  "                    #########.  ",
  "                   #####        ",
  "                  #####         ",
  "#                ######         ",
  " ###          ##########        ",
  "   ######################       ",
  "      ####################      ",
  "         #################      ",
  "           ######   ### ##      ",
  "            ####    ##   #      ",
  "            ###     ##          ",
  "            ###     ##          ",
  "           ####    ###          ",
};
// PTERANODON: appears at 60000 points
static const char* const DINO_PTERANODON[10] = {
  "  ##                            ",
  "   ####                         ",
  "    ######                      ",
  "     ########                   ",
  "      #########       ###       ",
  "       ##########   #####.######",
  "        ####################    ",
  "          ###############       ",
  "            #########           ",
  "             ##   ##            ",
};
// DIPLODOCUS: appears at 70000 points
static const char* const DINO_DIPLODOCUS[14] = {
  "                            ### ",
  "                          ######",
  "                         ####.# ",
  "                        ####    ",
  "            ########   ####     ",
  "         ##############         ",
  "#      ##############           ",
  " ##   ################          ",
  "  ######################        ",
  "     ##################         ",
  "       ####  ##### ####         ",
  "       ####  ##### ####         ",
  "       ####  ##### ####         ",
  "      #####  ##### #####        ",
};
// SPINOSAURUS: appears at 80000 points
static const char* const DINO_SPINOSAURUS[14] = {
  "         ## ### ##              ",
  "       #############            ",
  "      ###############           ",
  "     #################     ###  ",
  "    ###################  ###### ",
  "    ####################.#######",
  "#   ######################   ...",
  " ## #######################     ",
  "  ##########################    ",
  "      ##################  ##    ",
  "         ###      ###     #     ",
  "         ###      ###           ",
  "         ###      ###           ",
  "        ####     ####           ",
};
// BRACHIOSAURUS: appears at 90000 points
static const char* const DINO_BRACHIOSAURUS[19] = {
  "                       #####    ",
  "                      #.######  ",
  "                      ######    ",
  "                      ####      ",
  "                     ####       ",
  "                     ####       ",
  "                    ####        ",
  "                    ####        ",
  "                   ####         ",
  "             ##########         ",
  "         ###############        ",
  "#      #################        ",
  " ##  ###################        ",
  "  #####################         ",
  "       ##############           ",
  "        ####    #####           ",
  "        ####    #####           ",
  "        ####    #####           ",
  "       #####   ######           ",
};
// T-REX: appears at 100000 points
static const char* const DINO_TREX[19] = {
  "                      #######   ",
  "                     #########  ",
  "                     ##.########",
  "                     ###########",
  "                     #####.....#",
  "                     #####      ",
  "                    ######      ",
  "                   #########    ",
  "#                 ########      ",
  " ##             ##########      ",
  "  ####      #############       ",
  "    ####################        ",
  "      #################         ",
  "         ############           ",
  "          ####  #####           ",
  "          ###     ###           ",
  "          ###     ###           ",
  "         ###      ###           ",
  "        ####     #####          ",
};

static const uint8_t NUM_DINOS = 10;
static const DinoDef DINO_DEFS[NUM_DINOS] = {
  { "VELOCIRAPTOR", DINO_VELOCIRAPTOR, 18 },
  { "STEGOSAURUS", DINO_STEGOSAURUS, 14 },
  { "TRICERATOPS", DINO_TRICERATOPS, 13 },
  { "ANKYLOSAURUS", DINO_ANKYLOSAURUS, 11 },
  { "PARASAUROLOPHUS", DINO_PARASAUROLOPHUS, 17 },
  { "PTERANODON", DINO_PTERANODON, 10 },
  { "DIPLODOCUS", DINO_DIPLODOCUS, 14 },
  { "SPINOSAURUS", DINO_SPINOSAURUS, 14 },
  { "BRACHIOSAURUS", DINO_BRACHIOSAURUS, 19 },
  { "T-REX", DINO_TREX, 19 },
};
static const uint32_t MILESTONE_STEP = 10000;      // a new dinosaur every 10,000 points;
                                                   // the 10th (100,000) ends the game

// ---------------------------------------------------------------------------
// 5x7 font (same as the sensor display), 6 px pitch, bit 0 = top row
// ---------------------------------------------------------------------------
static const int CHAR_PITCH = 6;
static const char FONT_CHARS[] = " !%-./0123456789:ABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const uint8_t FONT_5X7[][5] = {
  {0x00,0x00,0x00,0x00,0x00}, {0x00,0x00,0x5F,0x00,0x00}, {0x23,0x13,0x08,0x64,0x62},
  {0x08,0x08,0x08,0x08,0x08}, {0x00,0x60,0x60,0x00,0x00}, {0x20,0x10,0x08,0x04,0x02},
  {0x3E,0x41,0x41,0x41,0x3E}, {0x00,0x42,0x7F,0x40,0x00}, {0x42,0x61,0x51,0x49,0x46},
  {0x21,0x41,0x45,0x4B,0x31}, {0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39},
  {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03}, {0x36,0x49,0x49,0x49,0x36},
  {0x06,0x49,0x49,0x29,0x1E}, {0x00,0x36,0x36,0x00,0x00},
  {0x7E,0x11,0x11,0x11,0x7E}, {0x7F,0x49,0x49,0x49,0x36}, {0x3E,0x41,0x41,0x41,0x22},
  {0x7F,0x41,0x41,0x22,0x1C}, {0x7F,0x49,0x49,0x49,0x41}, {0x7F,0x09,0x09,0x09,0x01},
  {0x3E,0x41,0x49,0x49,0x7A}, {0x7F,0x08,0x08,0x08,0x7F}, {0x00,0x41,0x7F,0x41,0x00},
  {0x20,0x40,0x41,0x3F,0x01}, {0x7F,0x08,0x14,0x22,0x41}, {0x7F,0x40,0x40,0x40,0x40},
  {0x7F,0x02,0x0C,0x02,0x7F}, {0x7F,0x04,0x08,0x10,0x7F}, {0x3E,0x41,0x41,0x41,0x3E},
  {0x7F,0x09,0x09,0x09,0x06}, {0x3E,0x41,0x51,0x21,0x5E}, {0x7F,0x09,0x19,0x29,0x46},
  {0x46,0x49,0x49,0x49,0x31}, {0x01,0x01,0x7F,0x01,0x01}, {0x3F,0x40,0x40,0x40,0x3F},
  {0x1F,0x20,0x40,0x20,0x1F}, {0x3F,0x40,0x38,0x40,0x3F}, {0x63,0x14,0x08,0x14,0x63},
  {0x07,0x08,0x70,0x08,0x07}, {0x61,0x51,0x49,0x45,0x43},
};

// ---------------------------------------------------------------------------
// Game state
// ---------------------------------------------------------------------------
GameState state = ST_MENU;
float    position   = 0;      // distance travelled along the track
float    playerX    = 0;      // lateral position, -1..+1 = road edges
float    speed      = 0;
float    skyOffset  = 0;
float    crashTimer = 0;
float    steerVis   = 0;      // -1..1, for the steering wobble of the sprite
uint8_t  lives      = 3;
uint32_t score      = 0;
uint32_t bestScore  = 0;
uint32_t overtakes  = 0;
float    trackLen   = 0;
uint8_t  menuSel    = MI_START;
uint8_t  speedIdx   = 2;      // 240 km/h
uint8_t  trafficIdx = 1;      // NORMAL
uint8_t  livesIdx   = 1;      // 3
float    maxSpeed   = 22.0f;  // world units / s, from speedIdx
uint8_t  numTraffic = 4;      // from trafficIdx
float    resetMsgTimer = 0;   // shows "DONE" after RESET BEST
uint8_t  milestones = 0;      // dinosaurs unlocked this game (0..10)
float    bannerTimer = 0;     // milestone banner on screen
float    gatePos    = 0;      // track distance of the JURASSIC gate (ending)
float    winTimer   = 0;
uint8_t  endPhase   = 0;      // ending: 0 = approach, 1 = stopped at the gate, 2 = drive through
float    endHold    = 0;
RoadDino roadDinos[3];        // the last few dinosaurs placed beside the road
uint8_t  roadDinoNext = 0;

Button btn1 = { PIN_BTN1, false, false, 0, false };
Button btn2 = { PIN_BTN2, false, false, 0, false };
Button btn3 = { PIN_BTN3, false, false, 0, false };
Button btn4 = { PIN_BTN4, false, false, 0, false };
uint32_t lastMs     = 0;

Traffic traffic[MAX_TRAFFIC];

float rowCenter[H];           // road centre per screen row (filled by drawRoad)
float rowHalfW[H];            // road half width per screen row

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
void setBacklight(bool on) {
  if (PIN_BACKLIGHT < 0) return;               // backlight wired straight to 5V
  digitalWrite(PIN_BACKLIGHT, on ? BACKLIGHT_ON_LEVEL : !BACKLIGHT_ON_LEVEL);
}

// Debounce (20 ms) and detect the press edge
void updateButton(Button& b) {
  bool raw = (digitalRead(b.pin) == BTN_PRESSED_LEVEL);
  uint32_t now = millis();
  if (raw != b.lastRaw) { b.lastRaw = raw; b.lastChange = now; }
  b.pressedEdge = false;
  if (now - b.lastChange >= 20 && raw != b.stable) {
    b.stable = raw;
    b.pressedEdge = raw;
  }
}

void applySettings() {
  maxSpeed   = SPEED_OPTS_KMH[speedIdx] / KMH_PER_UNIT;
  numTraffic = TRAFFIC_OPTS[trafficIdx];
}

void saveSettings() {
  prefs.putUChar("spd", speedIdx);
  prefs.putUChar("trf", trafficIdx);
  prefs.putUChar("liv", livesIdx);
}

static void text(int x, int yTop, const char* s) {
  for (; *s; s++, x += CHAR_PITCH) {
    char c = toupper((unsigned char)*s);
    const char* f = strchr(FONT_CHARS, c);
    if (!f || c == '\0') continue;
    const uint8_t* g = FONT_5X7[f - FONT_CHARS];
    for (int col = 0; col < 5; col++)
      for (int row = 0; row < 7; row++)
        if (g[col] & (1 << row)) u8g2.drawPixel(x + col, yTop + row);
  }
}

static int textWidth(const char* s) {
  int n = strlen(s);
  return n ? n * CHAR_PITCH - 1 : 0;
}

static void textCentered(int yTop, const char* s) {
  text((W - textWidth(s)) / 2, yTop, s);
}

// Curvature at a track distance, eased over the first 12 units of each segment
float curveAt(float d) {
  d = fmodf(d, trackLen);
  if (d < 0) d += trackLen;
  for (int i = 0; i < TRACK_N; i++) {
    if (d < TRACK[i].length) {
      float prev = TRACK[(i + TRACK_N - 1) % TRACK_N].curve;
      float cur  = TRACK[i].curve;
      if (d < 12.0f) return prev + (cur - prev) * (d / 12.0f);
      return cur;
    }
    d -= TRACK[i].length;
  }
  return 0;
}

// Scaled sprite, horizontally centred on cx, bottom row at 'bottom'
static void drawSpriteEx(const char* const* rows, int w, int h, int cx, int bottom, float s, bool mirror) {
  int dw = (int)(w * s + 0.5f), dh = (int)(h * s + 0.5f);
  if (dw < 2) dw = 2;
  if (dh < 1) dh = 1;
  int x0 = cx - dw / 2, y0 = bottom - dh + 1;
  for (int j = 0; j < dh; j++) {
    int sy = j * h / dh;
    for (int i = 0; i < dw; i++) {
      int sx = i * w / dw;
      char c = rows[sy][mirror ? (w - 1 - sx) : sx];
      if (c == ' ') continue;
      u8g2.setDrawColor(c == '#' ? 1 : 0);
      u8g2.drawPixel(x0 + i, y0 + j);
    }
  }
  u8g2.setDrawColor(1);
}

static void drawSprite(const char* const* rows, int w, int h, int cx, int bottom, float s) {
  drawSpriteEx(rows, w, h, cx, bottom, s, false);
}

// Distant/mid-size car: white body so it shows up on the black asphalt,
// with a narrower cabin, black rear window, tail lights and wheel gaps.
static void drawCarSimple(int cx, int bottom, float s) {
  int dw = (int)(CAR_W * s + 0.5f), dh = (int)(CAR_H * s + 0.5f);
  if (dw < 2) dw = 2;
  if (dh < 1) dh = 1;
  int x0 = cx - dw / 2, y0 = bottom - dh + 1;
  int cabinH = dh / 3, inset = dw / 5;

  u8g2.setDrawColor(0);                                        // white body
  if (cabinH > 0) u8g2.drawBox(x0 + inset, y0, dw - 2 * inset, cabinH);
  u8g2.drawBox(x0, y0 + cabinH, dw, dh - cabinH);
  u8g2.setDrawColor(1);                                        // black details
  if (dh >= 4 && dw >= 4) u8g2.drawHLine(x0 + dw / 4, y0 + cabinH, dw - 2 * (dw / 4));   // rear window
  if (dh >= 5 && dw >= 8) {                                    // tail lights
    int ly = y0 + (dh * 2) / 3;
    u8g2.drawPixel(x0 + 1, ly);
    u8g2.drawPixel(x0 + dw - 2, ly);
  }
  if (dh >= 3 && dw >= 6) {                                    // gap between the wheels
    u8g2.drawHLine(x0 + dw / 5, bottom, dw - 2 * (dw / 5));
  }
}

// Screen row for a depth z (in front of the camera)
static int rowForZ(float z) { return HORIZON + (int)(FOCAL / z + 0.5f); }

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------
static void drawSky() {
  // Mountains: shaded silhouette that scrolls sideways in curves
  for (int x = 0; x < W; x++) {
    float t = x + skyOffset;
    int h = 6 + (int)(3.0f * sinf(t * 0.045f) + 2.0f * sinf(t * 0.11f + 1.3f));
    if (h < 1) h = 1;
    if (h > HORIZON - HUD_H - 2) h = HORIZON - HUD_H - 2;
    int top = HORIZON - h;
    u8g2.drawPixel(x, top);
    for (int y = top + 1; y < HORIZON; y++)
      if (((x + y) & 1) == 0) u8g2.drawPixel(x, y);
  }
  // Volcano rises in the middle of the horizon during the ending
  if (state == ST_ENDING || state == ST_WIN) {
    int vh = HORIZON - HUD_H - 1;                       // 13 px tall
    for (int r = 0; r < vh; r++) {
      int y = HORIZON - 1 - r;
      int half = 22 - (r * 17) / vh;                    // wide base, narrow crater
      u8g2.setDrawColor(0); u8g2.drawHLine(W / 2 - half - 1, y, 2 * half + 3); u8g2.setDrawColor(1);
      u8g2.drawHLine(W / 2 - half, y, 2 * half + 1);
    }
    u8g2.setDrawColor(0);                               // glowing crater
    u8g2.drawHLine(W / 2 - 3, HORIZON - vh, 7);
    u8g2.setDrawColor(1);
    uint32_t t = millis() / 150;                         // smoke puffs drifting up
    for (int k = 0; k < 3; k++) {
      int py = HORIZON - vh - 2 - (int)((t + k * 3) % 9) / 3;
      int px = W / 2 - 2 + (int)((t + k * 5) % 5);
      if (py > HUD_H) u8g2.drawPixel(px, py);
    }
  }
  u8g2.drawHLine(0, HORIZON, W);
}

static void drawRoad() {
  // Walk from the nearest row to the horizon, integrating the curve
  float x = 0, dx = 0, zPrev = 0;
  for (int y = H - 1; y > HORIZON; y--) {
    float z  = FOCAL / (y - HORIZON);
    float dz = z - zPrev;
    zPrev = z;
    dx += curveAt(position + z) * dz;
    x  += dx * dz;

    float cx = W / 2 + FOCAL * (x - playerX) / z;
    float hw = FOCAL * ROAD_W / z;
    rowCenter[y] = cx;
    rowHalfW[y]  = hw;

    bool stripe = ((long)floorf((position + z) / STRIPE_LEN)) & 1;
    int l = (int)(cx - hw + 0.5f), r = (int)(cx + hw + 0.5f);

    // Grass texture: sparse dots on alternate stripes (gives a sense of speed)
    if (stripe && (y & 1)) {
      for (int gx = (y >> 1) & 3; gx < W; gx += 4)
        if (gx < l - 1 || gx > r + 1) u8g2.drawPixel(gx, y);
    }

    // Asphalt
    u8g2.drawHLine(l, y, r - l + 1);

    // Rumble strips: white blocks inside a 1 px black edge, alternating
    int rw = (int)(hw * 0.14f);
    if (rw < 1) rw = 1;
    if (!stripe && r - l > 4) {
      u8g2.setDrawColor(0);
      u8g2.drawHLine(l + 1, y, rw);
      u8g2.drawHLine(r - rw, y, rw);
      u8g2.setDrawColor(1);
    }

    // Centre dashes
    if (stripe && hw > 3) {
      int cw = (int)(hw * 0.05f);
      if (cw < 1) cw = 1;
      u8g2.setDrawColor(0);
      u8g2.drawHLine((int)(cx - cw / 2.0f + 0.5f), y, cw);
      u8g2.setDrawColor(1);
    }
  }
}

static void drawPosts() {
  // Roadside poles on both sides
  float first = ceilf((position + 1.0f) / POST_GAP) * POST_GAP;
  for (float d = first + POST_GAP * 5; d >= first; d -= POST_GAP) {
    float z = d - position;
    int y = rowForZ(z);
    if (y <= HORIZON + 1 || y > H - 1) continue;
    float s = PLAYER_Z / z;
    int ph = (int)(18 * s + 0.5f);
    int pw = (int)(2 * s + 0.5f);
    if (ph < 2) ph = 2;
    if (pw < 1) pw = 1;
    for (int side = -1; side <= 1; side += 2) {
      int px = (int)(rowCenter[y] + side * rowHalfW[y] * 1.35f + 0.5f);
      u8g2.drawBox(px - pw / 2, y - ph + 1, pw, ph);
      if (pw >= 2) {                              // white reflector near the top
        u8g2.setDrawColor(0);
        u8g2.drawBox(px - pw / 2, y - ph + 1 + ph / 5, pw, (ph / 6) > 0 ? ph / 6 : 1);
        u8g2.setDrawColor(1);
      }
    }
  }
}

static void drawDinos() {
  for (int k = 0; k < 3; k++) {
    const RoadDino& d = roadDinos[k];
    if (d.idx >= NUM_DINOS) continue;
    float z = d.pos - position;
    if (z < 1.3f || z > 80.0f) continue;
    int y = rowForZ(z);
    int yl = y > H - 1 ? H - 1 : y;
    if (yl <= HORIZON) continue;
    float s = PLAYER_Z / z * 1.3f;                       // a bit larger than a car
    int x = (int)(rowCenter[yl] + d.side * rowHalfW[yl] * 1.9f + 0.5f);
    const DinoDef& def = DINO_DEFS[d.idx];
    drawSpriteEx(def.rows, DINO_W, def.h, x, y, s, d.side > 0);   // always faces the road
  }
}

static void drawGate() {
  if (state != ST_ENDING) return;
  float z = gatePos - position;
  if (z < 1.3f || z > 90.0f) return;
  int y = rowForZ(z);
  int yl = y > H - 1 ? H - 1 : y;
  if (yl <= HORIZON) return;
  float s  = PLAYER_Z / z;
  float hw = rowHalfW[yl] * 1.25f;
  int cx = (int)(rowCenter[yl] + 0.5f);
  int ph = (int)(30 * s + 0.5f), pw = (int)(5 * s + 0.5f), bh = (int)(11 * s + 0.5f);
  if (ph < 3) ph = 3;
  if (pw < 1) pw = 1;
  if (bh < 2) bh = 2;
  int lx = (int)(cx - hw), rx = (int)(cx + hw);
  bool showSign = (rx - lx > 52);
  if (showSign && bh < 9) bh = 9;                        // room for the text
  int top = y - ph + 1;
  u8g2.drawBox(lx - pw / 2, top, pw, ph);                // stone pillars
  u8g2.drawBox(rx - pw / 2, top, pw, ph);
  u8g2.drawBox(lx - pw, top - bh, rx - lx + 2 * pw, bh); // sign beam
  if (showSign) {                                        // sign text once it is big enough
    u8g2.setDrawColor(0);
    text(cx - textWidth("JURASSIC") / 2, top - bh + (bh - 7) / 2, "JURASSIC");
    u8g2.setDrawColor(1);
  }
}

static void drawBanner() {
  if (state == ST_ENDING && endPhase == 0 && gatePos - position < 14.0f) {   // slowing down for the gate
    u8g2.drawBox(0, HUD_H + 1, W, 10);
    u8g2.setDrawColor(0);
    text((W - textWidth("ENTERING JURASSIC")) / 2, HUD_H + 2, "ENTERING JURASSIC");
    u8g2.setDrawColor(1);
    return;
  }
  if (bannerTimer <= 0 || milestones == 0) return;
  if (state != ST_PLAY && state != ST_ENDING && state != ST_CRASH) return;
  char buf[24];
  snprintf(buf, sizeof(buf), "%uK %s", (unsigned)(milestones * (MILESTONE_STEP / 1000)), DINO_DEFS[milestones - 1].name);
  u8g2.drawBox(0, HUD_H + 1, W, 10);
  u8g2.setDrawColor(0);
  text((W - textWidth(buf)) / 2, HUD_H + 2, buf);
  u8g2.setDrawColor(1);
}

static void drawWin() {
  u8g2.clearBuffer();
  u8g2.drawBox(0, 0, W, HUD_H);
  u8g2.setDrawColor(0);
  text((W - textWidth("JURASSIC")) / 2, 2, "JURASSIC");
  u8g2.setDrawColor(1);
  text((W - textWidth("YOU MADE IT!")) / 2, 12, "YOU MADE IT!");
  char buf[24];
  snprintf(buf, sizeof(buf), "SCORE %lu", (unsigned long)score);
  text((W - textWidth(buf)) / 2, 22, buf);

  // Parade: each of the 10 dinosaurs walks across, one after another, with its name
  uint32_t t = millis();
  int idx = (t / 2400) % NUM_DINOS;
  float f = (t % 2400) / 2400.0f;                         // 0..1 across the screen
  const DinoDef& def = DINO_DEFS[idx];
  int x = (int)(W + DINO_W / 2 - f * (W + DINO_W));      // right to left
  drawSpriteEx(def.rows, DINO_W, def.h, x, 53, 1.0f, true);
  u8g2.drawHLine(0, 54, W);
  text((W - textWidth(def.name)) / 2, 57, def.name);
  u8g2.sendBuffer();
}

static void drawTraffic() {
  // Sort far -> near so nearer cars are drawn on top
  int order[MAX_TRAFFIC];
  for (int i = 0; i < numTraffic; i++) order[i] = i;
  for (int i = 0; i < numTraffic; i++)
    for (int j = i + 1; j < numTraffic; j++)
      if (traffic[order[j]].pos > traffic[order[i]].pos) { int t = order[i]; order[i] = order[j]; order[j] = t; }

  for (int k = 0; k < numTraffic; k++) {
    const Traffic& t = traffic[order[k]];
    float z = t.pos - position;
    if (z < 1.3f || z > DRAW_DIST) continue;
    int y = rowForZ(z);
    int yl = y > H - 1 ? H - 1 : y;
    if (yl <= HORIZON) continue;
    float x = rowCenter[yl] + (t.lane / ROAD_W) * rowHalfW[yl];
    float s = PLAYER_Z / z;
    if (s >= 0.8f) drawSprite(CAR_SPRITE, CAR_W, CAR_H, (int)(x + 0.5f), y, s);   // close: full sprite
    else           drawCarSimple((int)(x + 0.5f), y, s);                         // far: simple white car
  }
}

static void drawPlayer() {
  int cx = W / 2;
  int bottom = CAR_BOTTOM;
  if (state == ST_CRASH) {                          // shake
    cx += (int)(sinf(millis() * 0.08f) * 3);
  } else if (speed > 1) {
    cx += (int)(steerVis * 2);                       // lean into the turn
    if (fabsf(playerX) > ROAD_W - 0.05f && (millis() / 60) % 2) bottom -= 1;  // rough grass
  }
  drawSprite(CAR_SPRITE, CAR_W, CAR_H, cx, bottom, 1.0f);
}

static void drawHud() {
  u8g2.setDrawColor(1);
  u8g2.drawBox(0, 0, W, HUD_H);
  u8g2.setDrawColor(0);

  char buf[16];
  snprintf(buf, sizeof(buf), "%d", (int)(speed * KMH_PER_UNIT + 0.5f));
  text(2, 2, buf);
  text(2 + textWidth(buf) + 3, 2, "KM/H");

  // Lives as small cars
  int livesX = W / 2 - (lives * 7) / 2;               // centred, up to 5 icons
  for (int i = 0; i < lives; i++) {
    int x = livesX + i * 7;
    u8g2.drawBox(x + 1, 2, 3, 2);
    u8g2.drawBox(x, 4, 5, 3);
    u8g2.setDrawColor(1); u8g2.drawPixel(x + 2, 5); u8g2.setDrawColor(0);
    u8g2.drawPixel(x, 7); u8g2.drawPixel(x + 4, 7);
  }

  snprintf(buf, sizeof(buf), "%lu", (unsigned long)score);
  text(W - 2 - textWidth(buf), 2, buf);
  u8g2.setDrawColor(1);
}

static void drawPanel(const char* l1, const char* l2, const char* l3) {
  int lines = l3 ? 3 : 2;
  int h = 8 + lines * 10;
  int y = (H - h) / 2 + 4;
  u8g2.setDrawColor(0);
  u8g2.drawBox(14, y, W - 28, h);
  u8g2.setDrawColor(1);
  u8g2.drawFrame(14, y, W - 28, h);
  u8g2.drawFrame(16, y + 2, W - 32, h - 4);
  textCentered(y + 5, l1);
  textCentered(y + 15, l2);
  if (l3) textCentered(y + 25, l3);
}

static void drawMenu() {
  u8g2.clearBuffer();

  // Header: title + best score
  u8g2.drawBox(0, 0, W, HUD_H);
  u8g2.setDrawColor(0);
  text(2, 2, "ROAD RUSH");
  char buf[20];
  snprintf(buf, sizeof(buf), "BEST %lu", (unsigned long)bestScore);
  text(W - 2 - textWidth(buf), 2, buf);
  u8g2.setDrawColor(1);

  static const char* const LABELS[MI_COUNT] = { "START", "MAX SPEED", "TRAFFIC", "LIVES", "RESET BEST" };
  for (int i = 0; i < MI_COUNT; i++) {
    int y = 13 + i * 10;
    char val[16] = "";
    switch (i) {
      case MI_SPEED:   snprintf(val, sizeof(val), "%u KM/H", SPEED_OPTS_KMH[speedIdx]); break;
      case MI_TRAFFIC: snprintf(val, sizeof(val), "%s", TRAFFIC_NAMES[trafficIdx]); break;
      case MI_LIVES:   snprintf(val, sizeof(val), "%u", LIVES_OPTS[livesIdx]); break;
      case MI_RESET:   if (resetMsgTimer > 0) snprintf(val, sizeof(val), "DONE"); break;
    }
    if (i == menuSel) {                                  // selected row: inverted bar
      u8g2.drawBox(0, y - 2, W, 10);
      u8g2.setDrawColor(0);
    }
    text(4, y, LABELS[i]);
    if (val[0]) text(W - 4 - textWidth(val), y, val);
    u8g2.setDrawColor(1);
  }
  u8g2.sendBuffer();
}

static void render() {
  if (state == ST_MENU) { drawMenu(); return; }
  if (state == ST_WIN)  { drawWin();  return; }

  u8g2.clearBuffer();
  drawSky();
  drawRoad();
  drawPosts();
  drawDinos();
  drawGate();
  drawTraffic();
  drawPlayer();
  drawHud();
  drawBanner();

  char buf[20];
  if (state == ST_PAUSE) {
    drawPanel("PAUSED", "BTN3 RESUME", "BTN2 MENU");
  } else if (state == ST_GAMEOVER) {
    snprintf(buf, sizeof(buf), "SCORE %lu", (unsigned long)score);
    char l3[20];
    switch ((millis() / 1500) % 3) {                     // rotate: best score, then the button hints
      case 0:  snprintf(l3, sizeof(l3), score >= bestScore ? "NEW BEST!" : "BEST %lu", (unsigned long)bestScore); break;
      case 1:  snprintf(l3, sizeof(l3), "BTN3 PLAY AGAIN"); break;
      default: snprintf(l3, sizeof(l3), "BTN2 MENU"); break;
    }
    drawPanel("GAME OVER", buf, l3);
  } else if (state == ST_CRASH && (millis() / 120) % 2) {
    u8g2.setDrawColor(2);                            // XOR flash of the road area
    u8g2.drawBox(0, HUD_H, W, H - HUD_H);
    u8g2.setDrawColor(1);
  }
  u8g2.sendBuffer();
}

// ---------------------------------------------------------------------------
// Game logic
// ---------------------------------------------------------------------------
static void spawnTraffic(Traffic& t, float minAhead, float maxAhead) {
  static const float LANES[] = { -0.5f, 0.5f, 0.0f };
  for (int tries = 0; tries < 10; tries++) {
    t.pos   = position + minAhead + random(0, (long)(maxAhead - minAhead));
    t.lane  = LANES[random(0, 3)];
    t.speed = 6.0f + random(0, 80) / 10.0f;          // 6..14 units/s
    bool clear = true;
    for (int i = 0; i < numTraffic; i++) {
      if (&traffic[i] == &t) continue;
      if (fabsf(traffic[i].pos - t.pos) < 10.0f) { clear = false; break; }
    }
    if (clear) return;
  }
}

// Put a dinosaur beside the road, a little way ahead
static void placeDino(uint8_t idx, float ahead) {
  RoadDino& d = roadDinos[roadDinoNext];
  roadDinoNext = (roadDinoNext + 1) % 3;
  d.pos  = position + ahead;
  d.side = (idx % 2) ? 1 : -1;                          // alternate sides
  d.idx  = idx;
}

// 100,000 points: clear the traffic and head for the JURASSIC gate
static void startEnding() {
  state    = ST_ENDING;
  gatePos  = position + 90.0f;
  endPhase = 0;
  roadDinos[(roadDinoNext + 2) % 3].pos = gatePos + 0.6f;   // the T-REX stands guard next to the gate
  for (int i = 0; i < MAX_TRAFFIC; i++) traffic[i].pos = -1e9f;
}

static void checkMilestones() {
  while (milestones < NUM_DINOS && score >= (uint32_t)(milestones + 1) * MILESTONE_STEP) {
    bool last = (milestones == NUM_DINOS - 1);
    placeDino(milestones, 70.0f);
    milestones++;
    bannerTimer = 3.0f;
    if (last) startEnding();
  }
}

static void resetGame() {
  position = 0; playerX = 0; speed = 0; skyOffset = 0;
  milestones = 0; bannerTimer = 0; roadDinoNext = 0;
  for (int i = 0; i < 3; i++) roadDinos[i].idx = 0xFF;
  lives = LIVES_OPTS[livesIdx]; score = 0; overtakes = 0; steerVis = 0;
  for (int i = 0; i < MAX_TRAFFIC; i++) traffic[i].pos = -1000;
  for (int i = 0; i < numTraffic; i++) spawnTraffic(traffic[i], 60 + i * 25, 70 + i * 25);  // a few seconds of free road first
}

static void updatePlay(float dt) {
  if (bannerTimer > 0) bannerTimer -= dt;
  bool L = btn1.stable, R = btn4.stable;

  // Speed
  bool offroad = fabsf(playerX) > ROAD_W - 0.05f;
  if (L && R) speed -= BRAKE * dt;
  else        speed += ACCEL * dt * (1.0f - 0.5f * speed / maxSpeed);
  float maxS = offroad ? OFFROAD_MAX : maxSpeed;
  if (speed > maxS) speed = max(maxS, speed - 18.0f * dt);
  if (speed < 0) speed = 0;

  // Steering (stronger at speed) and outward drift in curves
  float steer = (L && !R) ? -1.0f : (R && !L) ? 1.0f : 0.0f;
  steerVis += (steer - steerVis) * min(1.0f, dt * 8.0f);
  playerX += steer * STEER_RATE * dt * (0.3f + 0.7f * min(1.0f, speed / 22.0f));
  playerX -= curveAt(position + PLAYER_Z) * speed * speed * CENTRIFUGAL * dt;
  if (playerX < -2.2f) playerX = -2.2f;
  if (playerX >  2.2f) playerX =  2.2f;

  position  += speed * dt;
  skyOffset += curveAt(position) * speed * dt * 90.0f;

  // Traffic
  for (int i = 0; i < numTraffic; i++) {
    Traffic& t = traffic[i];
    t.pos += t.speed * dt;
    float z = t.pos - position;
    if (z < 0.5f) {                                  // overtaken
      overtakes++;
      spawnTraffic(t, 60, 100);
    } else if (z > 130.0f) {                         // pulled away far ahead
      spawnTraffic(t, 60, 100);
    } else if (fabsf(z - PLAYER_Z) < 0.7f && fabsf(t.lane - playerX) < 0.5f) {
      // Crash
      state = ST_CRASH;
      crashTimer = 1.3f;
      speed = 0;
      if (lives) lives--;
      t.pos += 25.0f;                                // move the car clear
    }
  }

  score = (uint32_t)(position * 10.0f) + overtakes * 100;
  checkMilestones();
}

// Ending: the car drives itself to the gate, stops to show it, then drives through
static void updateEnding(float dt) {
  if (bannerTimer > 0) bannerTimer -= dt;
  float z = gatePos - position;
  if (endPhase == 0) {                                   // approach, slowing down near the gate
    float cruise = maxSpeed < 15.0f ? maxSpeed : 15.0f;
    if (z < 14.0f) cruise = max(2.0f, (z - 3.2f) * 1.4f);
    speed += (cruise - speed) * min(1.0f, dt * 2.0f);
    if (z <= 3.3f) { endPhase = 1; endHold = 2.5f; speed = 0; }
  } else if (endPhase == 1) {                            // stopped in front of the gate
    speed = 0;
    endHold -= dt;
    if (endHold <= 0) endPhase = 2;
  } else {                                               // drive through
    speed += 6.0f * dt;
  }
  playerX  += (0.0f - playerX) * min(1.0f, dt * 2.0f);
  steerVis += (0.0f - steerVis) * min(1.0f, dt * 8.0f);
  position  += speed * dt;
  skyOffset += curveAt(position) * speed * dt * 90.0f;
  score = (uint32_t)(position * 10.0f) + overtakes * 100;
  if (position > gatePos - PLAYER_Z + 0.5f) {           // through the gate
    state = ST_WIN;
    winTimer = 0;
    if (score > bestScore) { bestScore = score; prefs.putUInt("best", bestScore); }
  }
}

static void updateCrash(float dt) {
  crashTimer -= dt;
  if (bannerTimer > 0) bannerTimer -= dt;
  for (int i = 0; i < numTraffic; i++) traffic[i].pos += traffic[i].speed * dt;
  if (crashTimer <= 0) {
    if (lives > 0) {
      state = ST_PLAY;
      playerX = 0;                                   // back to the middle of the road
    } else {
      state = ST_GAMEOVER;
      crashTimer = 1.0f;                             // ignore buttons for 1 s
      if (score > bestScore) {
        bestScore = score;
        prefs.putUInt("best", bestScore);
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Arduino
// ---------------------------------------------------------------------------
void setup() {
  if (PIN_BACKLIGHT >= 0) pinMode(PIN_BACKLIGHT, OUTPUT);
  setBacklight(true);

  // GPIO39/34/35 are input-only without internal pull-ups (external 10k pull-ups needed).
  // GPIO32 can use its internal pull-up as well.
  pinMode(PIN_BTN1, INPUT);
  pinMode(PIN_BTN2, INPUT);
  pinMode(PIN_BTN3, INPUT);
  pinMode(PIN_BTN4, BTN_PRESSED_LEVEL == LOW ? INPUT_PULLUP : INPUT);

  Serial.begin(115200);
  u8g2.begin();

  prefs.begin("roadrush", false);
  bestScore  = prefs.getUInt("best", 0);
  speedIdx   = prefs.getUChar("spd", 2);
  trafficIdx = prefs.getUChar("trf", 1);
  livesIdx   = prefs.getUChar("liv", 1);
  if (speedIdx >= N_SPEED)     speedIdx = 2;
  if (trafficIdx >= N_TRAFFIC) trafficIdx = 1;
  if (livesIdx >= N_LIVES)     livesIdx = 1;
  applySettings();

  for (int i = 0; i < TRACK_N; i++) trackLen += TRACK[i].length;
  randomSeed(esp_random());
  resetGame();
  lastMs = millis();
}

void loop() {
  uint32_t now = millis();
  float dt = (now - lastMs) / 1000.0f;
  lastMs = now;
  if (dt > 0.05f) dt = 0.05f;

  updateButton(btn1);
  updateButton(btn2);
  updateButton(btn3);
  updateButton(btn4);

  switch (state) {
    case ST_MENU:
      if (resetMsgTimer > 0) resetMsgTimer -= dt;
      if (btn1.pressedEdge) menuSel = (menuSel + MI_COUNT - 1) % MI_COUNT;   // BTN1 (left): up
      if (btn4.pressedEdge || btn2.pressedEdge) menuSel = (menuSel + 1) % MI_COUNT;  // BTN4 (right) / BTN2: down
      if (btn3.pressedEdge) {                                            // BTN3: change / start
        switch (menuSel) {
          case MI_START:   resetGame(); state = ST_PLAY; break;
          case MI_SPEED:   speedIdx   = (speedIdx + 1) % N_SPEED;     applySettings(); saveSettings(); break;
          case MI_TRAFFIC: trafficIdx = (trafficIdx + 1) % N_TRAFFIC; applySettings(); saveSettings(); break;
          case MI_LIVES:   livesIdx   = (livesIdx + 1) % N_LIVES;     saveSettings(); break;
          case MI_RESET:   bestScore = 0; prefs.putUInt("best", 0); resetMsgTimer = 1.5f; break;
        }
      }
      break;
    case ST_PLAY:
      if (btn3.pressedEdge) state = ST_PAUSE;                            // BTN3: pause
      else updatePlay(dt);
      break;
    case ST_PAUSE:
      if (btn3.pressedEdge)      state = ST_PLAY;                        // BTN3: resume
      else if (btn2.pressedEdge) state = ST_MENU;                        // BTN2: quit to menu
      break;
    case ST_CRASH:
      updateCrash(dt);
      break;
    case ST_ENDING:
      updateEnding(dt);
      break;
    case ST_WIN:
      winTimer += dt;
      if (winTimer > 2.0f && (btn3.pressedEdge || btn2.pressedEdge)) state = ST_MENU;
      break;
    case ST_GAMEOVER:
      if (crashTimer > 0) crashTimer -= dt;                              // ignore buttons for 1 s
      else if (btn3.pressedEdge) { resetGame(); state = ST_PLAY; }       // BTN3: play again
      else if (btn2.pressedEdge) state = ST_MENU;                        // BTN2: menu
      break;
  }

  render();

  // Frame rate on the serial monitor (115200), once a second
  static uint32_t fpsT = 0, frames = 0;
  frames++;
  if (now - fpsT >= 1000) {
    Serial.printf("FPS: %lu\n", (unsigned long)frames);
    frames = 0;
    fpsT = now;
  }
}

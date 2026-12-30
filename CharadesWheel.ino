/*
  Charades Wheel — M5Stack Dial
  ──────────────────────────────
  5 categories selectable from a menu via the rotary encoder:
    0 - Movies          (pool_movies.h)
    1 - Animals         (pool_animals.h)
    2 - Professions     (pool_jobs.h)
    3 - Historical      (pool_history.h)
    4 - Silly Scenarios (pool_silly.h)

  Flow:
    MENU  → turn dial to pick category → tap to enter
    IDLE  → tap to spin
    SPINNING → auto-stops within 5s
    RESULT → full-screen card → tap to dismiss (slot refreshes with random pick)
    → back to IDLE (tap again to return to MENU)

  NVS namespaces: "ch_mov", "ch_ani", "ch_job", "ch_his", "ch_sil"
  Each stores 36 slot indices + "poolPtr".
*/

#include <M5Dial.h>
#include <Preferences.h>
#include <math.h>

#include "pool_movies.h"    // POOL_MOVIES[],  POOL_MOVIES_SIZE
#include "pool_animals.h"   // POOL_ANIMALS[], POOL_ANIMALS_SIZE
#include "pool_jobs.h"      // POOL_JOBS[],    POOL_JOBS_SIZE
#include "pool_history.h"   // POOL_HISTORY[], POOL_HISTORY_SIZE
#include "pool_silly.h"     // POOL_SILLY[],   POOL_SILLY_SIZE

// ── Category table ────────────────────────────────────────────────────────────
struct Category {
  const char*         label;
  const char* const*  pool;
  uint16_t            poolSize;
  const char*         nvsNS;      // NVS namespace (max 15 chars)
  uint32_t            accentR, accentG, accentB;  // result card top-bar colour
};

static const Category CATS[] = {
  { "MOVIES",     POOL_MOVIES,  POOL_MOVIES_SIZE,  "ch_mov", 140,  0,  0 },
  { "ANIMALS",    POOL_ANIMALS, POOL_ANIMALS_SIZE, "ch_ani",  20,100, 20 },
  { "JOBS",       POOL_JOBS,    POOL_JOBS_SIZE,    "ch_job",  20, 60,140 },
  { "HISTORY",    POOL_HISTORY, POOL_HISTORY_SIZE, "ch_his", 100, 60,  0 },
  { "SILLY",      POOL_SILLY,   POOL_SILLY_SIZE,   "ch_sil", 120,  0,120 },
};
static const uint8_t NUM_CATS = 5;

// ── Wheel order: 1–36, European roulette sequence ─────────────────────────────
static const uint8_t WHEEL_ORDER[] = {
  32,15,19,4,21,2,25,17,34,6,27,13,36,11,30,8,23,10,5,
  24,16,33,1,20,14,31,9,22,18,29,7,28,12,35,3,26
};
static const uint8_t WHEEL_SIZE = sizeof(WHEEL_ORDER);

static bool isRed(uint8_t n) {
  static const uint8_t reds[] = {1,3,5,7,9,12,14,16,18,19,21,23,25,27,30,32,34,36};
  for (auto r : reds) if (r == n) return true;
  return false;
}

// ── NVS per-category state ────────────────────────────────────────────────────
Preferences prefs;
static uint16_t slotMovie[NUM_CATS][36];
static uint16_t poolPtr[NUM_CATS];
static uint8_t  activeCat = 0;

void loadCatNVS(uint8_t c) {
  prefs.begin(CATS[c].nvsNS, false);
  poolPtr[c] = prefs.getUShort("poolPtr", 36);
  for (uint8_t i = 0; i < 36; i++) {
    char key[5]; sprintf(key, "s%02d", i);
    slotMovie[c][i] = prefs.getUShort(key, (uint16_t)i % CATS[c].poolSize);
  }
  prefs.end();
}

void saveCatSlot(uint8_t c, uint8_t slotIdx) {
  prefs.begin(CATS[c].nvsNS, false);
  char key[5]; sprintf(key, "s%02d", slotIdx);
  prefs.putUShort(key, slotMovie[c][slotIdx]);
  prefs.putUShort("poolPtr", poolPtr[c]);
  prefs.end();
}

void refreshSlot(uint8_t c, uint8_t slotIdx) {
  uint16_t ps = CATS[c].poolSize;
  uint16_t candidate; bool collision; int attempts = 0;
  do {
    candidate = random(ps);
    collision = false;
    for (uint8_t i = 0; i < 36; i++)
      if (slotMovie[c][i] == candidate) { collision = true; break; }
    attempts++;
  } while (collision && attempts < 200);
  poolPtr[c] = candidate;
  slotMovie[c][slotIdx] = candidate;
  saveCatSlot(c, slotIdx);
}

// ── Display / Canvas ──────────────────────────────────────────────────────────
M5Canvas canvas(&M5Dial.Display);
static const int W  = 240;
static const int CX = W/2, CY = W/2;

// Wheel geometry
static const float OUTER_R    = 108.0f;
static const float INNER_R    =  68.0f;
static const float BALL_TRACK = 116.0f;
static const float HUB_R      =  52.0f;

// Wheel colours (same for all cats)
static const uint32_t C_FELT     = 0x0B2D0B;
static const uint32_t C_WOOD     = 0x1C0A00;
static const uint32_t C_WOOD_HI  = 0x2E1200;
static const uint32_t C_GOLD     = 0xD4A017;
static const uint32_t C_GOLD_DIM = 0x8B6914;
static const uint32_t C_RED      = 0xC41200;
static const uint32_t C_BLACK_SL = 0x080808;

// ── States ────────────────────────────────────────────────────────────────────
enum State { MENU, IDLE, SPINNING, RESULT };
static State state = MENU;

// Menu
static int8_t menuSel = 0;
static long   encBase = 0;

// Spin
static float wheelAngle = 0.0f, wheelVel = 0.0f;
static const float FRICTION = 0.986f, STOP_VEL = 0.15f;
static float ballAngle = 0.0f, ballVel = 0.0f;
static const float BALL_FRICTION = 0.992f, BALL_DROP_VEL = 1.8f;
static bool  ballDropped = false;
static uint32_t spinStart = 0;
static const uint32_t SPIN_MAX_MS = 5000;

// Result
static uint8_t resultSlotIdx = 0, resultNumber = 0;

// ── Draw helpers ──────────────────────────────────────────────────────────────
void drawSlice(float s, float e, float IR, float OR, uint32_t col) {
  for (float a = s; a < e - 0.4f; a += 0.4f) {
    float a0 = a*DEG_TO_RAD, a1 = (a+0.4f)*DEG_TO_RAD;
    float x0i=CX+IR*cosf(a0),y0i=CY+IR*sinf(a0);
    float x1i=CX+IR*cosf(a1),y1i=CY+IR*sinf(a1);
    float x0o=CX+OR*cosf(a0),y0o=CY+OR*sinf(a0);
    float x1o=CX+OR*cosf(a1),y1o=CY+OR*sinf(a1);
    canvas.fillTriangle(x0i,y0i,x0o,y0o,x1o,y1o,col);
    canvas.fillTriangle(x0i,y0i,x1o,y1o,x1i,y1i,col);
  }
}

void drawRing(float r, int t, uint32_t col) {
  for (int i=0;i<t;i++) canvas.drawCircle(CX,CY,(int)r+i,col);
}

void drawWheel() {
  float sd = 360.0f / WHEEL_SIZE;
  canvas.fillSprite(C_FELT);
  canvas.fillCircle(CX,CY,119,C_WOOD);
  drawRing(117,2,C_WOOD_HI);

  for (uint8_t i=0;i<WHEEL_SIZE;i++) {
    uint8_t num=WHEEL_ORDER[i];
    float sa=wheelAngle-90.0f+i*sd;
    drawSlice(sa,sa+sd,INNER_R,OUTER_R,isRed(num)?C_RED:C_BLACK_SL);
  }
  for (uint8_t i=0;i<WHEEL_SIZE;i++) {
    float a=(wheelAngle-90.0f+i*sd)*DEG_TO_RAD;
    for (int d=-1;d<=1;d++) {
      float aa=a+d*0.004f;
      canvas.drawLine(CX+(INNER_R+2)*cosf(aa),CY+(INNER_R+2)*sinf(aa),
                      CX+(OUTER_R-2)*cosf(aa),CY+(OUTER_R-2)*sinf(aa),C_GOLD);
    }
  }
  for (uint8_t i=0;i<WHEEL_SIZE;i++) {
    uint8_t num=WHEEL_ORDER[i];
    float sa=wheelAngle-90.0f+i*sd;
    float midA=(sa+sd/2.0f)*DEG_TO_RAD;
    float r=INNER_R+(OUTER_R-INNER_R)*0.52f;
    canvas.setTextSize(1); canvas.setTextColor(0xFFFFFF);
    canvas.setTextDatum(middle_center);
    canvas.drawString(String(num),(int)(CX+r*cosf(midA)),(int)(CY+r*sinf(midA)));
  }

  drawRing(OUTER_R+1,5,C_GOLD_DIM); drawRing(OUTER_R+2,4,C_GOLD);
  drawRing(INNER_R-5,1,C_GOLD_DIM); drawRing(INNER_R-4,4,C_GOLD);

  for (int d=0;d<18;d++) {
    float a=(d*20.0f)*DEG_TO_RAD;
    int dx=CX+115*cosf(a),dy=CY+115*sinf(a);
    canvas.fillCircle(dx,dy,2,0xE8E8E8); canvas.drawCircle(dx,dy,2,0x888888);
  }

  canvas.fillCircle(CX,CY,(int)(INNER_R-5),C_WOOD);
  for (int d=0;d<12;d++) {
    float a=(d*30.0f)*DEG_TO_RAD;
    canvas.drawLine(CX,CY,CX+(INNER_R-6)*cosf(a),CY+(INNER_R-6)*sinf(a),C_WOOD_HI);
  }

  drawRing(HUB_R-4,1,C_GOLD_DIM); drawRing(HUB_R-3,4,C_GOLD);
  canvas.fillCircle(CX,CY,(int)(HUB_R-4),0x100500);
  for (int s=0;s<8;s++) {
    float a=(s*45.0f)*DEG_TO_RAD;
    canvas.drawLine(CX,CY,CX+(int)((HUB_R-6)*cosf(a)),CY+(int)((HUB_R-6)*sinf(a)),C_GOLD_DIM);
  }
  canvas.fillCircle(CX,CY,9,C_GOLD);
  canvas.fillCircle(CX,CY,6,C_WOOD);
  canvas.fillCircle(CX,CY,3,C_GOLD);
}

void drawBall() {
  float r=ballDropped?(INNER_R+OUTER_R)/2.0f:BALL_TRACK;
  float a=ballAngle*DEG_TO_RAD;
  int bx=CX+r*cosf(a),by=CY+r*sinf(a);
  canvas.fillCircle(bx,by,5,0xF5F0E8);
  canvas.fillCircle(bx-1,by-1,2,0xFFFFFF);
  canvas.drawCircle(bx,by,5,0xBBB0A0);
}

void drawPointer() {
  canvas.fillTriangle(CX-6,2,CX+6,2,CX,20,C_GOLD);
  canvas.drawTriangle(CX-6,2,CX+6,2,CX,20,C_GOLD_DIM);
  canvas.fillCircle(CX,3,3,C_GOLD);
}

// ── Hub screens ───────────────────────────────────────────────────────────────
void drawHubCatLabel() {
  // Show current category name in hub
  canvas.setTextDatum(middle_center);
  canvas.setTextSize(1);
  canvas.setTextColor(C_GOLD);
  canvas.drawString(CATS[activeCat].label, CX, CY-6);
  canvas.setTextColor(0x888888);
  canvas.drawString("TAP SPIN", CX, CY+6);
}

void drawHubSpinning() {
  canvas.setTextDatum(middle_center);
  canvas.setTextSize(1);
  canvas.setTextColor(C_GOLD);
  canvas.drawString("...", CX, CY);
}

// ── Menu screen ───────────────────────────────────────────────────────────────
void drawMenu() {
  // Deep navy background — visible and easy on the eyes
  canvas.fillSprite(canvas.color888(12, 18, 40));

  uint32_t gold    = canvas.color888(212, 160,  23);
  uint32_t offwhite = canvas.color888(220, 220, 220);  // bright unselected text

  // Title
  canvas.setTextDatum(middle_center);
  canvas.setTextSize(2);
  canvas.setTextColor(gold);
  canvas.drawString("CHARADES", CX, 22);
  canvas.fillRect(10, 36, W-20, 2, gold);

  // Category list
  int itemH   = 32;
  int listTop = 46;
  for (uint8_t i = 0; i < NUM_CATS; i++) {
    int y   = listTop + i * itemH;
    bool sel = (i == menuSel);

    if (sel) {
      // Filled accent bar for selected item
      uint32_t ac = canvas.color888(CATS[i].accentR, CATS[i].accentG, CATS[i].accentB);
      canvas.fillRoundRect(8, y, W-16, itemH-4, 6, ac);
    } else {
      // Subtle outline box for unselected items
      canvas.drawRoundRect(8, y, W-16, itemH-4, 6, canvas.color888(60, 70, 100));
    }

    canvas.setTextDatum(middle_center);
    canvas.setTextSize(sel ? 2 : 1);
    canvas.setTextColor(sel ? canvas.color888(255, 245, 220) : offwhite);
    canvas.drawString(CATS[i].label, CX, y + (itemH-4)/2);
  }

  canvas.fillRect(10, W-18, W-20, 2, gold);
  canvas.setTextSize(1);
  canvas.setTextColor(canvas.color888(160, 160, 160));
  canvas.setTextDatum(middle_center);
  canvas.drawString("TURN TO SELECT  TAP TO PLAY", CX, W-8);
}

// ── Full-screen result card ───────────────────────────────────────────────────
void drawResultScreen() {
  const Category& cat = CATS[activeCat];
  const char* text = cat.pool[slotMovie[activeCat][resultSlotIdx]];

  uint32_t ivory   = canvas.color888(253,245,230);
  uint32_t deepred = canvas.color888(cat.accentR, cat.accentG, cat.accentB);
  uint32_t txtcol  = canvas.color888(
    max(0, (int)cat.accentR - 20),
    max(0, (int)cat.accentG - 20),
    max(0, (int)cat.accentB - 20)
  );

  canvas.fillSprite(ivory);
  canvas.fillRect(0, 0, W, 44, deepred);

  // Category label in bar
  canvas.setTextDatum(middle_center);
  canvas.setTextSize(1);
  canvas.setTextColor(ivory);
  canvas.drawString(cat.label, CX, 12);

  // Slot number
  canvas.setTextSize(2);
  canvas.drawString(String(resultNumber), CX, 30);

  // Gold divider
  canvas.fillRect(10, 44, W-20, 3, canvas.color888(212,160,23));

  // Text — word-wrap to fit display, up to 5 lines
  String t = String(text);
  String lines[5];
  int lineCount = 0;
  String current = "";
  int start = 0;
  const int MAX_CHARS = 16;

  while (start <= (int)t.length() && lineCount < 5) {
    int space = t.indexOf(' ', start);
    if (space == -1) space = t.length();
    String word = t.substring(start, space);
    if (current.length() == 0) {
      current = word;
    } else if ((int)(current.length()+1+word.length()) <= MAX_CHARS) {
      current += " " + word;
    } else {
      lines[lineCount++] = current;
      current = word;
    }
    start = space + 1;
    if (start > (int)t.length()) break;
  }
  if (current.length() > 0 && lineCount < 5) lines[lineCount++] = current;

  int lineH = 22;
  int areaTop = 54, areaBot = 200;
  int totalH = lineCount * lineH;
  int startY = areaTop + (areaBot - areaTop - totalH) / 2 + lineH / 2;

  canvas.setTextSize(2);
  canvas.setTextColor(deepred);
  canvas.setTextDatum(middle_center);
  for (int i = 0; i < lineCount; i++)
    canvas.drawString(lines[i], CX, startY + i * lineH);

  canvas.fillRect(10, 202, W-20, 3, canvas.color888(212,160,23));
  canvas.setTextSize(1);
  canvas.setTextColor(deepred);
  canvas.setTextDatum(middle_center);
  canvas.drawString("TAP TO CONTINUE", CX, 220);
}

// ── Wheel logic ───────────────────────────────────────────────────────────────
uint8_t slotIdxAtPointer() {
  float sd = 360.0f / WHEEL_SIZE;
  float n = fmodf(360.0f - (wheelAngle - 90.0f) + 360.0f, 360.0f);
  return (uint8_t)(n / sd) % WHEEL_SIZE;
}

void startSpin() {
  wheelVel = 8.0f + random(60) * 0.1f;
  ballVel  = -(6.0f + random(40) * 0.1f);
  ballAngle = random(360);
  ballDropped = false;
  spinStart = millis();
  state = SPINNING;
}

// ── Setup ─────────────────────────────────────────────────────────────────────
void setup() {
  auto cfg = M5.config();
  M5Dial.begin(cfg, true, false);  // encoder=true
  M5Dial.Display.setBrightness(220);
  canvas.createSprite(W, W);
  randomSeed(analogRead(0));
  for (uint8_t c = 0; c < NUM_CATS; c++) loadCatNVS(c);
  encBase = M5Dial.Encoder.read();
}

// ── Loop ──────────────────────────────────────────────────────────────────────
void loop() {
  M5Dial.update();
  auto touch = M5Dial.Touch.getDetail();
  bool tapped = touch.wasClicked();

  // Encoder — only active in MENU and IDLE (to go back to MENU)
  long encNow = M5Dial.Encoder.read();
  int notches = (encNow - encBase) / 4;
  if (notches != 0) {
    encBase += notches * 4;
    if (state == MENU) {
      menuSel = (menuSel + notches % NUM_CATS + NUM_CATS) % NUM_CATS;
    }
  }

  switch (state) {
    case MENU:
      if (tapped) {
        activeCat = menuSel;
        state = IDLE;
      }
      break;

    case IDLE:
      if (tapped) startSpin();
      // Long-press encoder button to go back to menu — use BtnA
      if (M5Dial.BtnA.wasPressed()) state = MENU;
      break;

    case SPINNING: {
      uint32_t elapsed = millis() - spinStart;
      float fr  = (elapsed > 4000) ? 0.92f : FRICTION;
      float bfr = (elapsed > 4000) ? 0.92f : BALL_FRICTION;

      wheelAngle += wheelVel; wheelVel *= fr;
      ballAngle  += ballVel;  ballVel  *= bfr;

      if (!ballDropped && fabsf(ballVel) < BALL_DROP_VEL) {
        ballDropped = true;
        float sd = 360.0f / WHEEL_SIZE;
        ballAngle = roundf(ballAngle / sd) * sd;
      }
      if (fabsf(wheelVel) < STOP_VEL || elapsed >= SPIN_MAX_MS) {
        wheelVel = ballVel = 0;
        resultSlotIdx = slotIdxAtPointer();
        resultNumber  = WHEEL_ORDER[resultSlotIdx];
        state = RESULT;
      }
      break;
    }

    case RESULT:
      if (tapped) {
        refreshSlot(activeCat, resultSlotIdx);
        state = IDLE;
      }
      break;
  }

  // ── Render ───────────────────────────────────────────────────────────────
  if (state == MENU) {
    drawMenu();
  } else if (state == RESULT) {
    drawResultScreen();
  } else {
    drawWheel();
    if (state == SPINNING) drawBall();
    drawPointer();
    drawHubCatLabel();
    if (state == SPINNING) drawHubSpinning();
  }

  canvas.pushSprite(0, 0);
  delay(16);
}

/*
  Charades Wheel — M5Stack Dial
  ──────────────────────────────
  5 categories via rotary encoder menu.
  Each spin shows ONE EASY + ONE HARD option from that category's pool.

  Pool headers: pool_movies.h, pool_animals.h, pool_jobs.h, pool_history.h, pool_silly.h
  Each defines POOL_X_EASY[], POOL_X_EASY_SIZE, POOL_X_HARD[], POOL_X_HARD_SIZE

  States: MENU → IDLE → SPINNING → RESULT → IDLE
  BtnA: return to MENU from IDLE
*/

#include <M5Dial.h>
#include <Preferences.h>
#include <math.h>

#include "pool_movies.h"
#include "pool_animals.h"
#include "pool_jobs.h"
#include "pool_history.h"
#include "pool_silly.h"

// ── Category table ────────────────────────────────────────────────────────────
struct Category {
  const char*         label;
  const char* const*  easyPool;
  uint16_t            easySize;
  const char* const*  hardPool;
  uint16_t            hardSize;
  const char*         nvsNS;
  uint8_t             accentR, accentG, accentB;
};

static const Category CATS[] = {
  { "MOVIES",  POOL_MOVIES_EASY,  POOL_MOVIES_EASY_SIZE,  POOL_MOVIES_HARD,  POOL_MOVIES_HARD_SIZE,  "ch_mov", 160,  20,  20 },
  { "ANIMALS", POOL_ANIMALS_EASY, POOL_ANIMALS_EASY_SIZE, POOL_ANIMALS_HARD, POOL_ANIMALS_HARD_SIZE, "ch_ani",  20, 130,  20 },
  { "JOBS",    POOL_JOBS_EASY,    POOL_JOBS_EASY_SIZE,    POOL_JOBS_HARD,    POOL_JOBS_HARD_SIZE,    "ch_job",  20,  80, 170 },
  { "HISTORY", POOL_HISTORY_EASY, POOL_HISTORY_EASY_SIZE, POOL_HISTORY_HARD, POOL_HISTORY_HARD_SIZE, "ch_his", 160, 110,   0 },
  { "SILLY",   POOL_SILLY_EASY,   POOL_SILLY_EASY_SIZE,   POOL_SILLY_HARD,   POOL_SILLY_HARD_SIZE,   "ch_sil", 140,   0, 160 },
};
static const uint8_t NUM_CATS = 5;

// ── Wheel order: 1–36 ────────────────────────────────────────────────────────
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

// ── NVS (tracks last-used pool indices to avoid immediate repeats) ─────────────
Preferences prefs;
static uint16_t lastEasy[NUM_CATS];
static uint16_t lastHard[NUM_CATS];

void loadNVS() {
  for (uint8_t c = 0; c < NUM_CATS; c++) {
    prefs.begin(CATS[c].nvsNS, false);
    lastEasy[c] = prefs.getUShort("le", 0);
    lastHard[c] = prefs.getUShort("lh", 0);
    prefs.end();
  }
}

void saveNVS(uint8_t c) {
  prefs.begin(CATS[c].nvsNS, false);
  prefs.putUShort("le", lastEasy[c]);
  prefs.putUShort("lh", lastHard[c]);
  prefs.end();
}

// Pick a random index different from last used
uint16_t pickRandom(uint16_t poolSize, uint16_t last) {
  uint16_t idx;
  int attempts = 0;
  do { idx = random(poolSize); attempts++; } while (idx == last && attempts < 50);
  return idx;
}

// ── Display / Canvas ──────────────────────────────────────────────────────────
M5Canvas canvas(&M5Dial.Display);
static const int W  = 240;
static const int CX = W/2, CY = W/2;

static const float OUTER_R    = 108.0f;
static const float INNER_R    =  68.0f;
static const float BALL_TRACK = 116.0f;
static const float HUB_R      =  52.0f;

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

static int8_t  menuSel   = 0;
static long    encBase   = 0;
static uint8_t activeCat = 0;

static float    wheelAngle = 0.0f, wheelVel = 0.0f;
static const float FRICTION = 0.986f, STOP_VEL = 0.15f;
static float    ballAngle = 0.0f, ballVel = 0.0f;
static const float BALL_FRICTION = 0.992f, BALL_DROP_VEL = 1.8f;
static bool     ballDropped = false;
static uint32_t spinStart = 0;
static const uint32_t SPIN_MAX_MS = 5000;

static uint8_t resultNumber = 0;
static String  resultEasy, resultHard;  // picked at spin-stop

// ── Word-wrap helper ──────────────────────────────────────────────────────────
// Fills `lines[]`, returns line count. maxChars per line.
int wordWrap(const String& t, String* lines, int maxLines, int maxChars) {
  int count = 0;
  String cur = "";
  int start = 0;
  while (start <= (int)t.length() && count < maxLines) {
    int sp = t.indexOf(' ', start);
    if (sp == -1) sp = t.length();
    String word = t.substring(start, sp);
    if (cur.length() == 0) {
      cur = word;
    } else if ((int)(cur.length() + 1 + word.length()) <= maxChars) {
      cur += " " + word;
    } else {
      lines[count++] = cur;
      cur = word;
    }
    start = sp + 1;
    if (start > (int)t.length()) break;
  }
  if (cur.length() > 0 && count < maxLines) lines[count++] = cur;
  return count;
}

// ── Draw helpers ──────────────────────────────────────────────────────────────
void drawSlice(float s, float e, float IR, float OR, uint32_t col) {
  for (float a = s; a < e - 0.4f; a += 0.4f) {
    float a0=a*DEG_TO_RAD, a1=(a+0.4f)*DEG_TO_RAD;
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
    float sa=wheelAngle-90.0f+i*sd;
    drawSlice(sa,sa+sd,INNER_R,OUTER_R,isRed(WHEEL_ORDER[i])?C_RED:C_BLACK_SL);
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
    float sa=wheelAngle-90.0f+i*sd;
    float midA=(sa+sd/2.0f)*DEG_TO_RAD;
    float r=INNER_R+(OUTER_R-INNER_R)*0.52f;
    canvas.setTextSize(1); canvas.setTextColor(0xFFFFFF);
    canvas.setTextDatum(middle_center);
    canvas.drawString(String(WHEEL_ORDER[i]),(int)(CX+r*cosf(midA)),(int)(CY+r*sinf(midA)));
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

void drawHubIdle() {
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

// ── Menu ──────────────────────────────────────────────────────────────────────
void drawMenu() {
  canvas.fillSprite(canvas.color888(12, 18, 40));
  uint32_t gold     = canvas.color888(212,160,23);
  uint32_t offwhite = canvas.color888(220,220,220);
  canvas.setTextDatum(middle_center);
  canvas.setTextSize(2);
  canvas.setTextColor(gold);
  canvas.drawString("CHARADES", CX, 22);
  canvas.fillRect(10,36,W-20,2,gold);
  int itemH=32, listTop=46;
  for (uint8_t i=0;i<NUM_CATS;i++) {
    int y=listTop+i*itemH;
    bool sel=(i==menuSel);
    if (sel) canvas.fillRoundRect(8,y,W-16,itemH-4,6,canvas.color888(CATS[i].accentR,CATS[i].accentG,CATS[i].accentB));
    else     canvas.drawRoundRect(8,y,W-16,itemH-4,6,canvas.color888(60,70,100));
    canvas.setTextDatum(middle_center);
    canvas.setTextSize(sel?2:1);
    canvas.setTextColor(sel?canvas.color888(255,245,220):offwhite);
    canvas.drawString(CATS[i].label, CX, y+(itemH-4)/2);
  }
  canvas.fillRect(10,W-18,W-20,2,gold);
  canvas.setTextSize(1);
  canvas.setTextColor(canvas.color888(160,160,160));
  canvas.setTextDatum(middle_center);
  canvas.drawString("TURN TO SELECT  TAP TO PLAY", CX, W-8);
}

// ── Result screen: EASY top half, HARD bottom half ───────────────────────────
void drawTextBlock(const String& text, int areaTop, int areaBot, uint32_t col, int maxChars) {
  String lines[4];
  int n = wordWrap(text, lines, 4, maxChars);
  int lineH  = 18;
  int totalH = n * lineH;
  int startY = areaTop + (areaBot - areaTop - totalH) / 2 + lineH / 2;
  canvas.setTextSize(2);
  canvas.setTextColor(col);
  canvas.setTextDatum(middle_center);
  for (int i = 0; i < n; i++)
    canvas.drawString(lines[i], CX, startY + i * lineH);
}

void drawResultScreen() {
  const Category& cat = CATS[activeCat];
  uint32_t ivory  = canvas.color888(253,245,230);
  uint32_t accent = canvas.color888(cat.accentR, cat.accentG, cat.accentB);
  uint32_t green  = canvas.color888(20,160,20);
  uint32_t red    = canvas.color888(190,20,20);
  uint32_t gold   = canvas.color888(212,160,23);

  canvas.fillSprite(ivory);

  // ── Top bar: category + slot number ──────────────────────────────────────
  canvas.fillRect(0, 0, W, 32, accent);
  canvas.setTextDatum(middle_center);
  canvas.setTextSize(1);
  canvas.setTextColor(ivory);
  canvas.drawString(String(cat.label) + "  #" + String(resultNumber), CX, 16);
  canvas.fillRect(0, 32, W, 3, gold);

  // ── EASY block (35–115) ───────────────────────────────────────────────────
  // Green label badge
  canvas.fillRoundRect(6, 36, 56, 16, 4, green);
  canvas.setTextSize(1);
  canvas.setTextColor(ivory);
  canvas.setTextDatum(middle_center);
  canvas.drawString("EASY", 34, 44);

  // Easy text
  drawTextBlock(resultEasy, 52, 112, green, 15);

  // ── Divider ───────────────────────────────────────────────────────────────
  canvas.fillRect(0, 115, W, 2, canvas.color888(200,180,150));

  // ── HARD block (117–210) ─────────────────────────────────────────────────
  // Red label badge
  canvas.fillRoundRect(6, 118, 56, 16, 4, red);
  canvas.setTextSize(1);
  canvas.setTextColor(ivory);
  canvas.setTextDatum(middle_center);
  canvas.drawString("HARD", 34, 126);

  // Hard text
  drawTextBlock(resultHard, 134, 205, red, 15);

  // ── Bottom bar ────────────────────────────────────────────────────────────
  canvas.fillRect(0, 207, W, 2, gold);
  canvas.setTextSize(1);
  canvas.setTextColor(accent);
  canvas.setTextDatum(middle_center);
  canvas.drawString("TAP TO CONTINUE", CX, 220);
}

// ── Wheel logic ───────────────────────────────────────────────────────────────
uint8_t slotIdxAtPointer() {
  float sd = 360.0f / WHEEL_SIZE;
  float n = fmodf(360.0f - (wheelAngle - 90.0f) + 360.0f, 360.0f);
  return (uint8_t)(n / sd) % WHEEL_SIZE;
}

void pickResult() {
  uint8_t c = activeCat;
  uint16_t ei = pickRandom(CATS[c].easySize, lastEasy[c]);
  uint16_t hi = pickRandom(CATS[c].hardSize, lastHard[c]);
  lastEasy[c] = ei;
  lastHard[c] = hi;
  resultEasy = String(CATS[c].easyPool[ei]);
  resultHard = String(CATS[c].hardPool[hi]);
  saveNVS(c);
}

void startSpin() {
  wheelVel    = 8.0f + random(60) * 0.1f;
  ballVel     = -(6.0f + random(40) * 0.1f);
  ballAngle   = random(360);
  ballDropped = false;
  spinStart   = millis();
  state       = SPINNING;
}

// ── Setup ─────────────────────────────────────────────────────────────────────
void setup() {
  auto cfg = M5.config();
  M5Dial.begin(cfg, true, false);
  M5Dial.Display.setBrightness(220);
  canvas.createSprite(W, W);
  randomSeed(analogRead(0));
  loadNVS();
  encBase = M5Dial.Encoder.read();
}

// ── Loop ──────────────────────────────────────────────────────────────────────
void loop() {
  M5Dial.update();
  auto touch = M5Dial.Touch.getDetail();
  bool tapped = touch.wasClicked();

  long encNow = M5Dial.Encoder.read();
  int notches = (encNow - encBase) / 4;
  if (notches != 0) {
    encBase += notches * 4;
    if (state == MENU)
      menuSel = (menuSel + notches % NUM_CATS + NUM_CATS) % NUM_CATS;
  }

  switch (state) {
    case MENU:
      if (tapped) { activeCat = menuSel; state = IDLE; }
      break;

    case IDLE:
      if (tapped) startSpin();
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
        resultNumber = WHEEL_ORDER[slotIdxAtPointer()];
        pickResult();
        state = RESULT;
      }
      break;
    }

    case RESULT:
      if (tapped) state = IDLE;
      break;
  }

  if (state == MENU) {
    drawMenu();
  } else if (state == RESULT) {
    drawResultScreen();
  } else {
    drawWheel();
    if (state == SPINNING) drawBall();
    drawPointer();
    drawHubIdle();
    if (state == SPINNING) drawHubSpinning();
  }

  canvas.pushSprite(0, 0);
  delay(16);
}

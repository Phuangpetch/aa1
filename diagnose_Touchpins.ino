/*
  Arduino Uno + 3.5" TFT UNO Shield (MCUFRIEND_kbv) + Resistive Touch
  - Non-flicker UI (draw static once, update only changed regions)
  - No "??" (use dtostrf for float formatting on AVR)
  - 4 touch buttons with active highlight
  - Auto stop when currentWeight >= targetWeight

  Touch pins (diagnosed):
    XM,XP = (A2, D8)
    YP,YM = (A3, D9)

  Mapping fix:
    screenX uses rawY, screenY uses rawX (axis swap)
*/

#include <MCUFRIEND_kbv.h>
#include <Adafruit_GFX.h>
#include <TouchScreen.h>

// ===== MUST be declared before use =====
struct Rect {
  int x, y, w, h;
};

MCUFRIEND_kbv tft;

// ===== Rotation =====
static const uint8_t ROT = 1;

// ===== Touch wiring =====
#define XM A2
#define XP 8
#define YP A3
#define YM 9

static const int TS_RP = 300;
TouchScreen ts = TouchScreen(XP, YP, XM, YM, TS_RP);

static const int MINPRESSURE = 120;
static const int MAXPRESSURE = 1000;

// ===== Touch calibration (use your working values) =====
static int RAW_MINX = 920;
static int RAW_MAXX = 150;
static int RAW_MINY = 940;
static int RAW_MAXY = 120;

// ===== Theme colors =====
static uint16_t C_BG, C_HEADER_BG, C_BORDER, C_TITLE, C_LABEL, C_GRAY;
static uint16_t C_BOX_FILL, C_BOX_BORDER, C_VALUE, C_UNIT;
static uint16_t C_BAR_BG, C_BAR_FILL;
static uint16_t C_BTN_FILL, C_BTN_FILL2;
static uint16_t C_BTN_ACTIVE_FILL, C_BTN_ACTIVE_BORDER, C_BTN_TEXT, C_BTN_TEXT_ACTIVE;

static uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}

// ===== UI model (demo; replace with HX711 later) =====
static float currentWeight = 0.00f;
static float targetWeight  = 50.00f;
static const float STEP_G  = 5.0f;

static bool motorRunning = false;
static uint8_t progressPct = 0;

// ===== Active flash =====
static int activeBtnId = -1;
static unsigned long activeUntilMs = 0;
static const unsigned long ACTIVE_FLASH_MS = 160;

// ===== Debounce =====
static unsigned long lastTouchMs = 0;
static const unsigned long TOUCH_DEBOUNCE_MS = 140;

// ===== Layout =====
static int W = 0, H = 0;
static int PAD = 10, GAP = 10;
static int headerH = 42;
static int colW = 0;
static int leftX = 0, rightX = 0;

static Rect boxCurrent;
static Rect boxTarget;
static Rect barRect;
static Rect motorRowRect;
static Rect btn[4];   // 0=SET ZERO, 1=-WT, 2=+WT, 3=START/STOP

// ===== Dirty tracking to minimize redraw =====
static float lastDrawCurrent = -9999.0f;
static float lastDrawTarget  = -9999.0f;
static uint8_t lastDrawPct   = 255;
static bool lastDrawMotor    = false;
static int lastFlashBtn      = -999;

// ===== Helpers =====
static int textWidthPx(const char* s, uint8_t textSize) {
  int len = 0;
  while (s && s[len]) len++;
  return len * 6 * textSize;
}

static void clampInt(int &v, int lo, int hi) {
  if (v < lo) v = lo;
  if (v > hi) v = hi;
}

static void floatToStr(char* out, float v) {
  // AVR-safe float formatting (no sprintf %f)
  dtostrf(v, 6, 2, out);
}

static void drawRoundPanel(int x, int y, int w, int h, uint16_t fill, uint16_t border) {
  tft.fillRoundRect(x, y, w, h, 8, fill);
  tft.drawRoundRect(x, y, w, h, 8, border);
}

static void centerText(int x, int y, int w, const char* s, uint8_t size, uint16_t color) {
  tft.setTextColor(color);
  tft.setTextSize(size);
  int tw = textWidthPx(s, size);
  int cx = x + (w - tw) / 2;
  if (cx < x + 4) cx = x + 4;
  tft.setCursor(cx, y);
  tft.print(s);
}

static void computeProgress() {
  if (targetWeight <= 0.01f) progressPct = 0;
  else {
    float p = (currentWeight / targetWeight) * 100.0f;
    if (p < 0) p = 0;
    if (p > 100) p = 100;
    progressPct = (uint8_t)(p + 0.5f);
  }
}

static bool isBtnActive(int id) {
  unsigned long now = millis();
  bool flash = (id == activeBtnId) && (now < activeUntilMs);
  if (id == 3) return motorRunning || flash; // latch for START/STOP
  return flash;
}

// ===== Static UI (draw once) =====
static void computeLayout() {
  W = tft.width();
  H = tft.height();

  PAD = (W >= 400) ? 10 : 8;
  GAP = (W >= 400) ? 10 : 6;
  headerH = 42;

  colW = (W - 2 * PAD - GAP) / 2;
  leftX = PAD;
  rightX = PAD + colW + GAP;

  int yLabels = PAD + headerH + 10;
  int yBoxes  = yLabels + 16;
  int boxH    = 62;

  boxCurrent = { leftX,  yBoxes, colW, boxH };
  boxTarget  = { rightX, yBoxes, colW, boxH };

  int yProgressTitle = yBoxes + boxH + 10;
  int yBar = yProgressTitle + 12;
  barRect = { PAD, yBar, W - 2 * PAD, 14 };

  int yMotor = yBar + barRect.h + 10;
  motorRowRect = { PAD, yMotor - 2, W - 2 * PAD, 16 };

  // Buttons (2x2)
  int yBtns = yMotor + 18;
  int bottomMargin = PAD + 8;
  int availableH = H - yBtns - bottomMargin;
  if (availableH < 90) {
    yBtns = H - bottomMargin - 90;
    availableH = H - yBtns - bottomMargin;
  }

  int btnGap = 10;
  int btnW = (W - 2 * PAD - btnGap) / 2;
  int btnH = (availableH - btnGap) / 2;
  if (btnH < 40) btnH = 40;

  int b1x = PAD;
  int b2x = PAD + btnW + btnGap;
  int b1y = yBtns;
  int b2y = yBtns + btnH + btnGap;

  btn[0] = { b1x, b1y, btnW, btnH };
  btn[1] = { b2x, b1y, btnW, btnH };
  btn[2] = { b1x, b2y, btnW, btnH };
  btn[3] = { b2x, b2y, W - PAD - b2x, btnH };
}

static void drawStaticUI() {
  tft.fillScreen(C_BG);
  tft.drawRect(4, 4, W - 8, H - 8, C_BORDER);

  // Header
  tft.fillRect(PAD, PAD, W - 2 * PAD, headerH, C_HEADER_BG);
  tft.setTextColor(C_TITLE);
  tft.setTextSize(2);
  tft.setCursor(PAD + 10, PAD + 12);
  tft.print("BLOOD SHAKER CONTROL");

  const char* modeText = "Mode: MANUAL";
  tft.setTextSize(1);
  int modeW = textWidthPx(modeText, 1);
  tft.setCursor(W - PAD - modeW - 10, PAD + 16);
  tft.print(modeText);

  // Labels
  int yLabels = PAD + headerH + 10;
  tft.setTextColor(C_LABEL);
  tft.setTextSize(1);
  tft.setCursor(leftX + 4, yLabels);
  tft.print("Current Weight (g)");

  tft.setCursor(rightX + 4, yLabels);
  tft.print("Load Cell Status:");

  const char* stepLabel = "Step: 5 g";
  int stepW = textWidthPx(stepLabel, 1);
  int stepX = rightX + colW - stepW - 4;
  if (stepX < rightX + textWidthPx("Load Cell Status:", 1) + 8) {
    tft.setCursor(rightX + 4, yLabels + 12);
    tft.print(stepLabel);
  } else {
    tft.setCursor(stepX, yLabels);
    tft.print(stepLabel);
  }

  // Value boxes frames (static)
  drawRoundPanel(boxCurrent.x, boxCurrent.y, boxCurrent.w, boxCurrent.h, C_BOX_FILL, C_BOX_BORDER);
  drawRoundPanel(boxTarget.x,  boxTarget.y,  boxTarget.w,  boxTarget.h,  C_BOX_FILL, C_BOX_BORDER);

  // Progress title (static)
  int yTitle = barRect.y - 12;
  tft.setTextColor(C_LABEL);
  tft.setTextSize(1);
  tft.setCursor(PAD + 4, yTitle);
  tft.print("Progress to Target");

  // Progress bar frame (static)
  tft.drawRoundRect(barRect.x, barRect.y, barRect.w, barRect.h, 6, C_BORDER);
  tft.fillRoundRect(barRect.x + 2, barRect.y + 2, barRect.w - 4, barRect.h - 4, 5, C_BAR_BG);

  // Motor label (static)
  tft.setTextColor(C_LABEL);
  tft.setTextSize(1);
  tft.setCursor(PAD + 4, motorRowRect.y + 2);
  tft.print("Motor Status:");
}

// ===== Dynamic UI updates (no flicker) =====
static void updateWeightBoxesIfNeeded() {
  if (currentWeight == lastDrawCurrent && targetWeight == lastDrawTarget) return;

  char buf[12];

  // Current: clear inner area only
  tft.fillRect(boxCurrent.x + 5, boxCurrent.y + 5, boxCurrent.w - 10, boxCurrent.h - 10, C_BOX_FILL);
  floatToStr(buf, currentWeight);
  tft.setTextColor(C_VALUE);
  tft.setTextSize(3);
  tft.setCursor(boxCurrent.x + 10, boxCurrent.y + 18);
  tft.print(buf);

  // Unit
  tft.setTextColor(C_UNIT);
  tft.setTextSize(1);
  tft.setCursor(boxCurrent.x + boxCurrent.w - 18, boxCurrent.y + boxCurrent.h - 16);
  tft.print("g");

  // Target
  tft.fillRect(boxTarget.x + 5, boxTarget.y + 5, boxTarget.w - 10, boxTarget.h - 10, C_BOX_FILL);
  floatToStr(buf, targetWeight);
  tft.setTextColor(C_VALUE);
  tft.setTextSize(3);
  tft.setCursor(boxTarget.x + 10, boxTarget.y + 18);
  tft.print(buf);

  tft.setTextColor(C_UNIT);
  tft.setTextSize(1);
  tft.setCursor(boxTarget.x + boxTarget.w - 18, boxTarget.y + boxTarget.h - 16);
  tft.print("g");

  lastDrawCurrent = currentWeight;
  lastDrawTarget  = targetWeight;
}

static void updateProgressIfNeeded() {
  if (progressPct == lastDrawPct) return;

  tft.fillRoundRect(barRect.x + 2, barRect.y + 2, barRect.w - 4, barRect.h - 4, 5, C_BAR_BG);
  int fillW = (int)((long)(barRect.w - 4) * progressPct / 100);
  if (fillW < 0) fillW = 0;
  if (fillW > (barRect.w - 4)) fillW = (barRect.w - 4);
  tft.fillRect(barRect.x + 2, barRect.y + 2, fillW, barRect.h - 4, C_BAR_FILL);

  int yTitle = barRect.y - 12;
  tft.fillRect(W - PAD - 50, yTitle - 1, 48, 12, C_BG);

  char pct[6];
  int p = progressPct;
  pct[0] = (p >= 100) ? '1' : ' ';
  pct[1] = '0' + ((p / 10) % 10);
  pct[2] = '0' + (p % 10);
  pct[3] = '%';
  pct[4] = '\0';

  tft.setTextColor(C_LABEL);
  tft.setTextSize(1);
  int pw = textWidthPx(pct, 1);
  tft.setCursor(W - PAD - pw - 4, yTitle);
  tft.print(pct);

  lastDrawPct = progressPct;
}

static void updateMotorRowIfNeeded() {
  if (motorRunning == lastDrawMotor) return;

  int statusX = PAD + 90;
  int statusY = motorRowRect.y + 2;
  int statusW = W - PAD - statusX - 4;
  tft.fillRect(statusX, statusY - 1, statusW, 12, C_BG);

  tft.setTextColor(C_GRAY);
  tft.setTextSize(1);
  tft.setCursor(statusX, statusY);
  if (motorRunning) tft.print("RUNNING  Speed:100% PWM:255");
  else             tft.print("STOPPED  Speed:  0% PWM:  0");

  lastDrawMotor = motorRunning;
}

static void drawOneButton(int id, const char* l1, const char* l2, bool accent) {
  Rect r = btn[id];
  bool active = isBtnActive(id);

  uint16_t fill   = active ? C_BTN_ACTIVE_FILL   : (accent ? C_BTN_FILL2 : C_BTN_FILL);
  uint16_t border = active ? C_BTN_ACTIVE_BORDER : C_BORDER;
  uint16_t text   = active ? C_BTN_TEXT_ACTIVE   : C_BTN_TEXT;

  tft.fillRoundRect(r.x, r.y, r.w, r.h, 10, fill);
  tft.drawRoundRect(r.x, r.y, r.w, r.h, 10, border);

  centerText(r.x, r.y + 10, r.w, l1, 1, text);
  if (l2 && l2[0]) centerText(r.x, r.y + 26, r.w, l2, 1, text);
}

static void updateButtons(bool force) {
  int flashNow = (activeBtnId >= 0 && millis() < activeUntilMs) ? activeBtnId : -1;
  if (!force && flashNow == lastFlashBtn) return;

  drawOneButton(0, "SET ZERO", "TARE", false);
  drawOneButton(1, "-WT", "-5 g", false);
  drawOneButton(2, "+WT", "+5 g", false);
  drawOneButton(3, "START", "STOP", true);

  lastFlashBtn = flashNow;
}

static void updateDynamicUI(bool forceButtons) {
  updateWeightBoxesIfNeeded();
  updateProgressIfNeeded();
  updateMotorRowIfNeeded();
  updateButtons(forceButtons);
}

// ===== Touch reading =====
static bool readTouchPixel(int &sx, int &sy, int &z) {
  TSPoint p = ts.getPoint();

  pinMode(XP, OUTPUT);
  pinMode(XM, OUTPUT);
  pinMode(YP, OUTPUT);
  pinMode(YM, OUTPUT);

  z = p.z;
  if (z < MINPRESSURE || z > MAXPRESSURE) return false;

  int rawX = p.x;
  int rawY = p.y;

  sx = map(rawY, RAW_MINY, RAW_MAXY, 0, tft.width());
  sy = map(rawX, RAW_MINX, RAW_MAXX, 0, tft.height());

  clampInt(sx, 0, tft.width() - 1);
  clampInt(sy, 0, tft.height() - 1);

  return true;
}

static bool pointInRect(int x, int y, const Rect& r) {
  return (x >= r.x && x < (r.x + r.w) && y >= r.y && y < (r.y + r.h));
}

static int hitTestButtons(int x, int y) {
  for (int i = 0; i < 4; i++) {
    if (pointInRect(x, y, btn[i])) return i;
  }
  return -1;
}

// ===== Actions =====
static void setActiveFlash(int id) {
  activeBtnId = id;
  activeUntilMs = millis() + ACTIVE_FLASH_MS;
  updateButtons(true);
}

static void applyButtonAction(int id) {
  if (id == 0) {
    Serial.println("ACTION: SET ZERO (TARE)");
    currentWeight = 0.0f;
  } else if (id == 1) {
    Serial.println("ACTION: -WT (target -= 5g)");
    targetWeight -= STEP_G;
    if (targetWeight < 0.0f) targetWeight = 0.0f;
  } else if (id == 2) {
    Serial.println("ACTION: +WT (target += 5g)");
    targetWeight += STEP_G;
  } else if (id == 3) {
    motorRunning = !motorRunning;
    Serial.print("ACTION: START/STOP -> motorRunning=");
    Serial.println(motorRunning ? "ON" : "OFF");
  }

  computeProgress();
  updateDynamicUI(true);
}

// ===== Demo simulation + Auto Stop =====
static void simulateWeight() {
  static unsigned long lastMs = 0;
  unsigned long now = millis();
  if (now - lastMs < 200) return;
  lastMs = now;

  if (!motorRunning) return;

  currentWeight += 0.6f;

  if (currentWeight >= targetWeight) {
    currentWeight = targetWeight;
    motorRunning = false;
    Serial.println("AUTO STOP: Target reached");
  }

  computeProgress();
  updateDynamicUI(true);
}

static void updateActiveFlashExpiry() {
  if (activeBtnId >= 0 && millis() >= activeUntilMs) {
    activeBtnId = -1;
    updateButtons(true);
  }
}

void setup() {
  Serial.begin(115200);
  Serial.println();
  Serial.println("UI + Touch + Non-flicker + AutoStop start...");

  C_BG        = rgb565(245, 248, 251);
  C_HEADER_BG = rgb565(238, 244, 248);
  C_BORDER    = rgb565(210, 220, 230);
  C_TITLE     = rgb565(40, 90, 120);
  C_LABEL     = rgb565(60, 95, 120);
  C_GRAY      = rgb565(110, 130, 140);

  C_BOX_FILL   = C_BG;
  C_BOX_BORDER = C_BORDER;
  C_VALUE      = rgb565(90, 170, 190);
  C_UNIT       = rgb565(130, 150, 160);

  C_BAR_BG     = rgb565(235, 240, 245);
  C_BAR_FILL   = rgb565(95, 185, 200);

  C_BTN_FILL   = rgb565(236, 240, 244);
  C_BTN_FILL2  = rgb565(225, 235, 242);
  C_BTN_ACTIVE_FILL   = rgb565(200, 230, 238);
  C_BTN_ACTIVE_BORDER = rgb565(90, 170, 190);
  C_BTN_TEXT         = C_TITLE;
  C_BTN_TEXT_ACTIVE  = C_TITLE;

  uint16_t ID = tft.readID();
  Serial.print("TFT ID: 0x");
  Serial.println(ID, HEX);
  if (ID == 0xD3D3) {
    Serial.println("ID 0xD3D3 detected. Using 0x9486 fallback...");
    ID = 0x9486;
  }

  tft.begin(ID);
  tft.setRotation(ROT);

  computeLayout();
  computeProgress();

  drawStaticUI();

  // Force initial dynamic draw
  lastDrawCurrent = -9999.0f;
  lastDrawTarget  = -9999.0f;
  lastDrawPct     = 255;
  lastDrawMotor   = !motorRunning;
  lastFlashBtn    = -999;
  updateDynamicUI(true);

  Serial.println("Ready: touch buttons.");
}

void loop() {
  simulateWeight();
  updateActiveFlashExpiry();

  int x, y, z;
  if (!readTouchPixel(x, y, z)) return;

  unsigned long now = millis();
  if (now - lastTouchMs < TOUCH_DEBOUNCE_MS) return;
  lastTouchMs = now;

  int id = hitTestButtons(x, y);
  if (id < 0) {
    Serial.print("TOUCH: x=");
    Serial.print(x);
    Serial.print(" y=");
    Serial.print(y);
    Serial.println(" -> no button");
    return;
  }

  Serial.print("TOUCH: x=");
  Serial.print(x);
  Serial.print(" y=");
  Serial.print(y);
  Serial.print(" z=");
  Serial.print(z);
  Serial.print(" -> button ");
  Serial.println(id);

  setActiveFlash(id);
  applyButtonAction(id);
}

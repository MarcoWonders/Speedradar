// MAR07 SpeedRadar firmware: CDM324 Doppler radar -> FFT -> speed on a 2.79" NV3007 TFT.
// Board: Seeed XIAO nRF52840 ("Seeed nRF52 Boards" core 1.1.x, the non-mbed one).
// Library: "GFX Library for Arduino" (Arduino_GFX), tested to compile with 1.7.0.
#include <Arduino_GFX_Library.h>
#include "doppler.h"

// ---- pins (schematic net names in comments)
constexpr int PIN_RADAR_IN = A0;  // /ADC, after the MAX9814 AGC. A1 = /PRE_ADC, raw preamp
constexpr int PIN_TFT_DC = D2;    // /DC
constexpr int PIN_TFT_RST = D3;   // /RES
constexpr int PIN_BTN1 = D4;      // SW2, to GND
constexpr int PIN_BTN2 = D5;      // SW3, to GND
constexpr int PIN_RADAR_EN = D6;  // /CDM_CTRL, HIGH = radar powered (Q2 pulls Q1's gate low)
constexpr int PIN_BL = D7;        // /BL, backlight
constexpr int PIN_TFT_CS = D9;    // /CS (this is the XIAO's MISO pin, see tftSPI below)
constexpr bool BL_ACTIVE_LOW = false;  // true if Q3/R12 are fitted instead of R11

// ---- tuning knobs: adjust on the bench
constexpr int N = 1024;            // FFT size
constexpr float FS = 8000;         // sample rate, Hz -> 128 ms per frame, 7.8 Hz (0.05 m/s) per bin
constexpr float F_MIN = 100;       // Hz, below the front end's ~106 Hz high-pass (0.6 m/s)
constexpr float F_MAX = 2400;      // Hz, ~15 m/s, well above a long jump run-up
constexpr float SNR_MIN = 8;       // peak / band mean needed to count as a target
constexpr int SPI_HZ = 16000000;   // drop to 8 MHz if the display shows garbage
// Bench injection test: D5 (SW3 pad 1, SW3 not fitted) outputs a 3.3 V square wave that steps
// through INJECT_MPS. Wire it through 1 Mohm to J1 pin 2 (/IF), radar unplugged. R1 = 1k,
// R3 = 130k, so /PRE gets ~0.43 V p-p, like a strong 3.3 mV radar signal (10 Mohm for a
// realistic level). BTN2 is off. The expected speed is shown top right ("inj") and in CSV column 6.
// PWM and SAADC share HFCLK, so this checks the chain and the analysis, not the clock accuracy.
constexpr bool INJECT = false; // false = normal operation
constexpr float INJECT_MPS[] = {1, 2, 4, 6, 8, 10, 12, 14};
constexpr uint32_t INJECT_STEP_MS = 4000;  // ~30 frames per speed
// Run graph right of the big digits: speed of the current or last run, frame by frame.
constexpr float RUN_MIN = 2.0f;   // m/s: a frame at least this fast starts or continues a run
constexpr int RUN_END = 8;        // this many slower frames in a row (~1.4 s) end the run
constexpr float RUN_SHOW = 5.0f;  // m/s: a run is only shown once it gets this fast
constexpr float G_MAX = 12.0f;    // m/s at the top of the graph, grid lines at 5 and 10 m/s
constexpr int GX = 312, GY = 26, GW = 112, GH = 74, G_PX = 4;  // box (digits end at x = 304), px per frame
constexpr int G_LW = 2;           // line width in px (1 was too thin on V1)
// SAADC timer divider: 16 MHz / FS must be a whole number in 80..2047 (FS >= ~7816 Hz)
static_assert(16000000 % (int)FS == 0 && 16000000 / (int)FS >= 80 && 16000000 / (int)FS <= 2047,
              "FS not reachable with the SAADC sample timer");

// D9 is wired to the display's CS, but on the XIAO it is also the default SPI MISO.
// The display is write-only, so give the SPI peripheral an unused pin for MISO
// (D18 = P0.11, only used by the IMU on the Sense variant, as an input) and drive D9 as CS.
SPIClass tftSPI(NRF_SPIM3, 18 /* dummy MISO */, D8 /* SCK */, D10 /* MOSI */);
Arduino_DataBus *bus = new Arduino_HWSPI(PIN_TFT_DC, PIN_TFT_CS, &tftSPI);
Arduino_GFX *gfx = new Arduino_NV3007(bus, PIN_TFT_RST, 3 /* landscape, 180 deg: 1 showed upside down on V1 */, false, 142, 428,
                                      12, 0, 14, 0, nv3007_279_init_operations,
                                      sizeof(nv3007_279_init_operations));

uint16_t samples[N];
float re[N], im[N];
float vmax = 0;  // peak speed since the last reset, m/s
bool kmh = true;
volatile bool btn1 = false, btn2 = false;

// 200 ms lockout against contact bounce
void onBtn1() { static uint32_t t; if (millis() - t > 200) { t = millis(); btn1 = true; } }
void onBtn2() { static uint32_t t; if (millis() - t > 200) { t = millis(); btn2 = true; } }

// N samples of A0 at exactly FS: the SAADC runs on its own timer (16 MHz / CC) and writes
// straight to RAM via EasyDMA. analogRead() re-inits the SAADC per call and can't hold 8 kHz
// (first bring-up: 753 of 1024 samples late). Returns the capture time in ms (128 expected).
int capture() {
  // The SAADC timer runs from HFCLK. TinyUSB only keeps the crystal on while USB is plugged in
  // (and stops it on unplug); on the RC oscillator every speed would be off by percents.
  const uint32_t xtalRunning = (CLOCK_HFCLKSTAT_SRC_Xtal << CLOCK_HFCLKSTAT_SRC_Pos)
                             | (CLOCK_HFCLKSTAT_STATE_Running << CLOCK_HFCLKSTAT_STATE_Pos);
  if ((NRF_CLOCK->HFCLKSTAT & xtalRunning) != xtalRunning) {
    NRF_CLOCK->EVENTS_HFCLKSTARTED = 0;
    NRF_CLOCK->TASKS_HFCLKSTART = 1;
    while (!NRF_CLOCK->EVENTS_HFCLKSTARTED) {}
    NRF_CLOCK->EVENTS_HFCLKSTARTED = 0;
  }
  const uint32_t t0 = millis();
  NRF_SAADC->RESOLUTION = SAADC_RESOLUTION_VAL_12bit;
  NRF_SAADC->OVERSAMPLE = SAADC_OVERSAMPLE_OVERSAMPLE_Bypass;
  for (int i = 0; i < 8; i++) {
    NRF_SAADC->CH[i].PSELP = SAADC_CH_PSELP_PSELP_NC;
    NRF_SAADC->CH[i].PSELN = SAADC_CH_PSELN_PSELN_NC;
  }
  NRF_SAADC->CH[0].CONFIG = (SAADC_CH_CONFIG_GAIN_Gain1_6 << SAADC_CH_CONFIG_GAIN_Pos)  // 0..3.6 V,
                          | (SAADC_CH_CONFIG_REFSEL_Internal << SAADC_CH_CONFIG_REFSEL_Pos)  // same as analogRead
                          | (SAADC_CH_CONFIG_TACQ_3us << SAADC_CH_CONFIG_TACQ_Pos)
                          | (SAADC_CH_CONFIG_MODE_SE << SAADC_CH_CONFIG_MODE_Pos);
  NRF_SAADC->CH[0].PSELP = SAADC_CH_PSELP_PSELP_AnalogInput0;  // PIN_RADAR_IN: A0 = P0.02 = AIN0
  NRF_SAADC->SAMPLERATE = (uint32_t)(16000000 / FS) | (SAADC_SAMPLERATE_MODE_Timers << SAADC_SAMPLERATE_MODE_Pos);
  NRF_SAADC->RESULT.PTR = (uint32_t)samples;  // results are int16; negatives fixed below
  NRF_SAADC->RESULT.MAXCNT = N;
  NRF_SAADC->ENABLE = SAADC_ENABLE_ENABLE_Enabled;

  NRF_SAADC->EVENTS_STARTED = 0;
  NRF_SAADC->TASKS_START = 1;
  while (!NRF_SAADC->EVENTS_STARTED) {}
  NRF_SAADC->EVENTS_STARTED = 0;
  NRF_SAADC->EVENTS_END = 0;
  NRF_SAADC->TASKS_SAMPLE = 1;  // one trigger, the internal timer does the rest
  while (!NRF_SAADC->EVENTS_END) {}
  NRF_SAADC->EVENTS_END = 0;
  NRF_SAADC->EVENTS_STOPPED = 0;
  NRF_SAADC->TASKS_STOP = 1;
  while (!NRF_SAADC->EVENTS_STOPPED) {}
  NRF_SAADC->EVENTS_STOPPED = 0;  // analogRead() expects all three events cleared on entry

  NRF_SAADC->SAMPLERATE = 0;  // back to task mode for analogRead() (battery)
  NRF_SAADC->ENABLE = SAADC_ENABLE_ENABLE_Disabled;
  for (int i = 0; i < N; i++)
    if (samples[i] > 4095) samples[i] = 0;  // small negative int16 near 0 V
  return millis() - t0;
}

float batteryVolts() {
  // XIAO divider 1M / 510k on P0.31, enabled by VBAT_ENABLE low (set once in setup)
  return analogRead(PIN_VBAT) * 3.6f / 4096 * 1510.0f / 510.0f;
}

// Feed a synthetic 10 m/s tone through the real analysis path.
bool selfTest() {
  const float hz = 10 * doppler::HZ_PER_MPS;
  for (int i = 0; i < N; i++)
    samples[i] = 2048 + 300 * sinf(2 * (float)M_PI * hz * i / FS) + random(-40, 40);
  doppler::Peak p = doppler::analyse(samples, re, im, N, FS, F_MIN, F_MAX, SNR_MIN);
  const bool ok = p.valid && fabsf(p.hz - hz) < FS / N / 2;
  Serial.printf("selftest: want %.1f Hz, got %.1f Hz snr %.1f -> %s\n", hz, p.hz, p.snr, ok ? "PASS" : "FAIL");
  return ok;
}

void drawSpeed(float mps, bool valid) {
  char s[8];
  const float f = kmh ? 3.6f : 1.0f;
  gfx->setTextColor(valid ? RGB565_WHITE : RGB565_DARKGREY, RGB565_BLACK);
  gfx->setTextSize(10);  // 60x80 px per character
  gfx->setCursor(4, 10);
  snprintf(s, sizeof s, "%5.1f", mps * f);
  gfx->print(s);

  gfx->setTextColor(RGB565_YELLOW, RGB565_BLACK);
  gfx->setTextSize(3);
  gfx->setCursor(4, 108);
  snprintf(s, sizeof s, "%5.1f", vmax * f);
  gfx->print("max ");
  gfx->print(s);
  gfx->setTextColor(RGB565_LIGHTGREY, RGB565_BLACK);
  gfx->setCursor(320, 108);
  gfx->print(kmh ? "km/h" : "m/s ");
}

// ponytail: one point per frame (~5.6/s), the last 28 frames (~5 s) of a run fit the box;
// overlapping FFT frames would double the rate if the curve looks too coarse.
constexpr int RUN_N = GW / G_PX;
static_assert(GX + (RUN_N - 1) * G_PX + G_PX / 2 + G_LW - 1 < GX + GW, "graph pen leaves the box (fillRect won't clear it)");
// The core builds with -Ofast (fast-math): isnan() is always false there, so a dropout is marked with -1.
constexpr float GAP = -1;
float cur[RUN_N], last[RUN_N];    // current run and last shown run, oldest first; GAP = dropout
int curLen = 0, lastLen = 0, runGap = RUN_END;  // points stored; slow frames since the last fast one
float curMax = 0;

void runPush(float v) {
  if (curLen == RUN_N) memmove(cur, cur + 1, --curLen * sizeof cur[0]);  // full: scroll left
  cur[curLen++] = v;
}

// Returns true when the graph changed. A run only replaces the shown one once it reaches
// RUN_SHOW, so jogging back through the beam or a stray peak doesn't wipe the last run-up.
bool runUpdate(float mps) {
  if (mps < RUN_MIN) {
    if (runGap < RUN_END) runGap++;
    return false;
  }
  if (runGap >= RUN_END) {                        // a new run starts
    if (curMax >= RUN_SHOW) { memcpy(last, cur, sizeof cur); lastLen = curLen; }
    curLen = 0;
    curMax = 0;
  } else {
    for (; runGap > 0; runGap--) runPush(GAP);    // dropouts inside the run show as gaps
  }
  runGap = 0;
  runPush(mps);
  curMax = fmaxf(curMax, mps);
  return curMax >= RUN_SHOW;
}

void runClear() { curLen = lastLen = 0; curMax = 0; runGap = RUN_END; }

void drawGraph() {
  const bool live = curMax >= RUN_SHOW;
  const float *run = live ? cur : last;
  const int runLen = live ? curLen : lastLen;
  gfx->fillRect(GX, GY, GW, GH, RGB565_BLACK);
  for (float v = 5; v < G_MAX; v += 5)
    gfx->drawFastHLine(GX, GY + GH - 1 - lroundf(v / G_MAX * (GH - 1)), GW, RGB565_DARKGREY);
  gfx->drawFastHLine(GX, GY + GH - 1, GW, RGB565_LIGHTGREY);
  int px = -1, py = 0;
  for (int i = 0; i < runLen; i++) {
    if (run[i] == GAP) { px = -1; continue; }
    const int x = GX + i * G_PX + G_PX / 2;
    const int y = GY + GH - 1 - lroundf(fminf(run[i], G_MAX) / G_MAX * (GH - 1));
    for (int dx = 0; dx < G_LW; dx++)  // G_LW x G_LW pen; +dx/+dy stays inside the box (x <= 423, y <= 88)
      for (int dy = 0; dy < G_LW; dy++)
        if (px >= 0) gfx->drawLine(px + dx, py + dy, x + dx, y + dy, RGB565_GREEN);
        else gfx->drawPixel(x + dx, y + dy, RGB565_GREEN);
    px = x; py = y;
  }
}

void drawBattery(float v) {
  char s[8];
  snprintf(s, sizeof s, "%.2fV", v);
  gfx->setTextSize(2);
  gfx->setTextColor(v < 3.5f ? RGB565_RED : RGB565_DARKGREY, RGB565_BLACK);
  gfx->setCursor(360, 4);
  gfx->print(s);
}

void setup() {
  pinMode(PIN_RADAR_EN, OUTPUT);
  digitalWrite(PIN_RADAR_EN, HIGH);
  pinMode(PIN_BL, OUTPUT);
  digitalWrite(PIN_BL, BL_ACTIVE_LOW ? LOW : HIGH);
  pinMode(VBAT_ENABLE, OUTPUT);
  digitalWrite(VBAT_ENABLE, LOW);  // keep LOW: when HIGH, P0.31 can see the full battery voltage
  pinMode(PIN_CHARGING_CURRENT, OUTPUT);
  digitalWrite(PIN_CHARGING_CURRENT, LOW);  // 100 mA charging instead of 50 mA
  pinMode(PIN_BTN1, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_BTN1), onBtn1, FALLING);
  if (INJECT) {
    pinMode(PIN_BTN2, OUTPUT);  // tone() only sets PSEL, not the GPIO direction
  } else {
    pinMode(PIN_BTN2, INPUT_PULLUP);
    attachInterrupt(digitalPinToInterrupt(PIN_BTN2), onBtn2, FALLING);
  }

  analogReference(AR_DEFAULT);  // 0..3.6 V
  analogReadResolution(12);

  Serial.begin(115200);
  gfx->begin(SPI_HZ);
  gfx->fillScreen(RGB565_BLACK);
  gfx->setTextSize(3);
  gfx->setCursor(4, 10);
  gfx->setTextColor(RGB565_WHITE);
  gfx->println("MAR07 SpeedRadar");
  const bool ok = selfTest();
  gfx->setTextColor(ok ? RGB565_GREEN : RGB565_RED);
  gfx->println(ok ? "selftest PASS" : "selftest FAIL");
  delay(1500);
  gfx->fillScreen(RGB565_BLACK);
  drawBattery(batteryVolts());
  if (!INJECT) drawGraph();  // the injection test uses this area
}

// Steps the injected tone every INJECT_STEP_MS. Returns the speed the analysis should find, m/s.
float injectStep() {
  static uint32_t t0;
  static int i = -1;
  static float expect = 0;
  if (i >= 0 && millis() - t0 < INJECT_STEP_MS) return expect;
  t0 = millis();
  i = (i + 1) % (int)(sizeof INJECT_MPS / sizeof INJECT_MPS[0]);
  const unsigned hz = lroundf(INJECT_MPS[i] * doppler::HZ_PER_MPS);
  tone(PIN_BTN2, hz);  // hardware PWM, keeps running during capture()
  // Tone.cpp divides a 125 kHz clock by the integer 125000 / hz; that is the real tone
  expect = 125000.0f / (125000 / hz) / doppler::HZ_PER_MPS;
  char s[8];
  snprintf(s, sizeof s, "%5.1f", expect * (kmh ? 3.6f : 1.0f));
  gfx->setTextSize(2);  // free area right of the big digits (they end at x = 304)
  gfx->setTextColor(RGB565_CYAN, RGB565_BLACK);
  gfx->setCursor(320, 40);
  gfx->print("inj");
  gfx->setCursor(320, 62);
  gfx->print(s);
  return expect;
}

void loop() {
  static uint32_t lastBat = 0;
  const float expect = INJECT ? injectStep() : 0;
  const int ms = capture();
  const doppler::Peak p = doppler::analyse(samples, re, im, N, FS, F_MIN, F_MAX, SNR_MIN);
  const float mps = p.valid ? p.hz / doppler::HZ_PER_MPS : 0;
  if (mps > vmax) vmax = mps;
  bool graph = runUpdate(mps);

  if (btn1) { btn1 = false; vmax = 0; runClear(); graph = true; }  // BTN1: reset max and graph
  if (btn2) { btn2 = false; kmh = !kmh; } // BTN2: km/h <-> m/s

  drawSpeed(mps, p.valid);
  if (graph && !INJECT) drawGraph();
  if (millis() - lastBat > 5000) {
    lastBat = millis();
    drawBattery(batteryVolts());
  }
  // CSV for bench tuning: Hz, m/s, SNR, valid, capture ms (128 expected), injected m/s (0 = off)
  Serial.printf("%.1f,%.2f,%.1f,%d,%d,%.2f\n", p.hz, mps, p.snr, p.valid, ms, expect);
}

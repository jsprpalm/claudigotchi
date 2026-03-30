// Claudigotchi — Tamagotchi-style hunger lifecycle powered by Claude Code usage.
// The creature feeds on tokens. Inactivity causes it to starve.

#define LGFX_USE_V1
#include <LovyanGFX.hpp>
#include <ArduinoJson.h>

// ---------------------------------------------------------------------------
// Display driver config for Waveshare ESP32-C6-Touch-LCD-1.47 (ST7789, 172x320)
// ---------------------------------------------------------------------------
class LGFX : public lgfx::LGFX_Device {
    lgfx::Panel_ST7789 _panel_instance;
    lgfx::Bus_SPI      _bus_instance;
    lgfx::Light_PWM    _light_instance;

public:
    LGFX(void) {
        {
            auto cfg = _bus_instance.config();
            cfg.spi_host    = SPI2_HOST;
            cfg.spi_mode    = 0;
            cfg.freq_write  = 40000000;
            cfg.freq_read   = 16000000;
            cfg.spi_3wire   = true;
            cfg.use_lock    = true;
            cfg.dma_channel = SPI_DMA_CH_AUTO;
            cfg.pin_sclk    = 1;
            cfg.pin_mosi    = 2;
            cfg.pin_miso    = -1;
            cfg.pin_dc      = 15;
            _bus_instance.config(cfg);
            _panel_instance.setBus(&_bus_instance);
        }
        {
            auto cfg = _panel_instance.config();
            cfg.pin_cs       = 14;
            cfg.pin_rst      = 22;
            cfg.pin_busy     = -1;
            cfg.panel_width  = 172;
            cfg.panel_height = 320;
            cfg.offset_x     = 34;
            cfg.offset_y     = 0;
            cfg.offset_rotation = 0;
            cfg.invert       = false;
            cfg.rgb_order    = false;
            cfg.dlen_16bit   = false;
            cfg.bus_shared   = false;
            cfg.memory_width = 172;
            cfg.memory_height = 320;
            _panel_instance.config(cfg);
        }
        {
            auto cfg = _light_instance.config();
            cfg.pin_bl      = 23;
            cfg.invert      = false;
            cfg.freq        = 44100;
            cfg.pwm_channel = 0;
            _light_instance.config(cfg);
            _panel_instance.setLight(&_light_instance);
        }
        setPanel(&_panel_instance);
    }
};

static LGFX tft;

// ---------------------------------------------------------------------------
// Colors
// ---------------------------------------------------------------------------
static const uint16_t COL_BG  = 0xFDE0;  // calibrated orange
static const uint16_t COL_EYE = TFT_BLACK;

// ---------------------------------------------------------------------------
// Screen geometry
// ---------------------------------------------------------------------------
static const int SCREEN_W = 320;
static const int SCREEN_H = 172;

// Eye baseline: width=1 unit, height=2 units, gap=6 units between inner edges
static const int EYE_W        = 28;
static const int EYE_H        = 56;
static const int EYE_EDGE_GAP = EYE_W * 6;
static const int EYE_CX       = SCREEN_W / 2;
static const int EYE_CY       = SCREEN_H / 2;

// Sprite for flicker-free rendering
static LGFX_Sprite canvas(&tft);

// ---------------------------------------------------------------------------
// Buzzer via LEDC (non-blocking tone)
// ---------------------------------------------------------------------------
static const int BUZZER_PIN     = 4;
static const int BUZZER_CHANNEL = 1;  // avoid channel 0 used by backlight
static bool      buzzerActive   = false;
static unsigned long buzzerOffMs = 0;

// Melody queue for non-blocking playback
struct Note { uint16_t freq; uint16_t durMs; };
static Note melodyBuf[12];
static int  melodyLen   = 0;
static int  melodyIdx   = 0;
static unsigned long melodyNextMs = 0;

static void buzzerSetup() {
    ledcAttach(BUZZER_PIN, 2000, 8);
}

static void buzzerTone(uint16_t freq, uint16_t durMs) {
    ledcWriteTone(BUZZER_PIN, freq);
    buzzerActive = true;
    buzzerOffMs = millis() + durMs;
}

static void buzzerOff() {
    ledcWriteTone(BUZZER_PIN, 0);
    buzzerActive = false;
}

static void melodyStart(const Note* notes, int count) {
    if (count > 12) count = 12;
    for (int i = 0; i < count; i++) melodyBuf[i] = notes[i];
    melodyLen = count;
    melodyIdx = 0;
    buzzerTone(melodyBuf[0].freq, melodyBuf[0].durMs);
    melodyNextMs = millis() + melodyBuf[0].durMs;
}

static void buzzerTick(unsigned long now) {
    // Melody playback
    if (melodyLen > 0) {
        if (now >= melodyNextMs) {
            melodyIdx++;
            if (melodyIdx < melodyLen) {
                buzzerTone(melodyBuf[melodyIdx].freq, melodyBuf[melodyIdx].durMs);
                melodyNextMs = now + melodyBuf[melodyIdx].durMs;
            } else {
                buzzerOff();
                melodyLen = 0;
            }
        }
        return;
    }
    // Single tone timeout
    if (buzzerActive && now >= buzzerOffMs) {
        buzzerOff();
    }
}

// ---------------------------------------------------------------------------
// Pseudo-random
// ---------------------------------------------------------------------------
static uint32_t rngVal = 12345;
static int rng(int lo, int hi) {
    rngVal ^= rngVal << 13;
    rngVal ^= rngVal >> 17;
    rngVal ^= rngVal << 5;
    return lo + (int)(rngVal % (uint32_t)(hi - lo + 1));
}

// ---------------------------------------------------------------------------
// States
// ---------------------------------------------------------------------------
enum CState {
    CS_HAPPY,
    CS_NEUTRAL,
    CS_HUNGRY,
    CS_UNDERFED,
    CS_STARVING,
    CS_EATING,
    CS_WAITING
};

static CState currentState = CS_NEUTRAL;
static CState prevState    = CS_NEUTRAL;

// Hunger system
static float hunger = 50.0f;
static unsigned long lastHungerTickMs = 0;
static unsigned long lastSerialMs     = 0;
static unsigned long eatingStartMs    = 0;
static unsigned long lastEatSoundMs   = 0;
static CState preEatingState          = CS_NEUTRAL;

// Waiting state machine
static bool     waitingPending   = false;   // "waiting" received, delay not elapsed
static unsigned long waitingRecvMs = 0;     // when "waiting" was received
static unsigned long waitingStartMs = 0;    // when waiting animation actually started
static const unsigned long WAITING_DELAY_MS = 10000;  // 10s before showing

// Midnight reset tracking
static unsigned long bootMs           = 0;
static unsigned long lastMidnightMs   = 0;
static const unsigned long DAY_MS     = 86400000UL;

// Timing
static unsigned long lastFrameMs = 0;
static unsigned long animTimeMs  = 0;
static bool needsRedraw = true;

// Ambient sound timing
static unsigned long lastAmbientMs = 0;

// Debug
static bool debugMode = false;

// Boot button (demo)
static const int BOOT_BTN_PIN = 9;

// Serial
static char serialBuf[256];
static int  serialBufPos = 0;

// ---------------------------------------------------------------------------
// Transition sounds (non-blocking melodies)
// ---------------------------------------------------------------------------
static void soundHappy() {
    static const Note m[] = {{523,80},{659,80},{784,80}};  // C5-E5-G5
    melodyStart(m, 3);
}

static void soundHungry() {
    static const Note m[] = {{440,150},{349,150}};  // A4-F4
    melodyStart(m, 2);
}

static void soundUnderfed() {
    static const Note m[] = {{330,100},{294,100}};  // E4-D4
    melodyStart(m, 2);
}

static void soundStarving() {
    static const Note m[] = {{440,75},{392,75},{349,75},{330,75},{294,75},{262,75},{0,50}};
    melodyStart(m, 7);
}

static void soundEating() {
    static const Note m[] = {{1047,60}};  // C6
    melodyStart(m, 1);
}

static void playTransitionSound(CState s) {
    switch (s) {
        case CS_HAPPY:    soundHappy();    break;
        case CS_HUNGRY:   soundHungry();   break;
        case CS_UNDERFED: soundUnderfed(); break;
        case CS_STARVING: soundStarving(); break;
        case CS_EATING:   soundEating();   break;
        case CS_NEUTRAL:  break;
    }
}

// ---------------------------------------------------------------------------
// State name for debug
// ---------------------------------------------------------------------------
static const char* stateName(CState s) {
    switch (s) {
        case CS_HAPPY:    return "happy";
        case CS_NEUTRAL:  return "neutral";
        case CS_HUNGRY:   return "hungry";
        case CS_UNDERFED: return "underfed";
        case CS_STARVING: return "starving";
        case CS_EATING:   return "eating";
        case CS_WAITING:  return "waiting";
    }
    return "?";
}

// Waiting sound — soft nudge that escalates
static void soundWaitingNudge(int stage) {
    if (stage == 0) {
        // Gentle R2 chirp
        static const Note m[] = {{784,60},{0,40},{784,60},{0,40},{1047,80}};
        melodyStart(m, 5);
    } else if (stage == 1) {
        // Insistent: rising warble
        static const Note m[] = {{784,50},{880,50},{1047,60},{0,30},{1047,60},{1200,80}};
        melodyStart(m, 6);
    } else {
        // Impatient: rapid R2 scream
        static const Note m[] = {{1047,40},{0,20},{1200,40},{0,20},{1400,40},{0,20},{1600,60},{0,30},{1600,80}};
        melodyStart(m, 9);
    }
}

// ---------------------------------------------------------------------------
// Determine state from hunger + activity
// ---------------------------------------------------------------------------
static CState deriveState(unsigned long now) {
    // Eating state lasts 2 seconds
    if (currentState == CS_EATING) {
        if ((now - eatingStartMs) < 2000) return CS_EATING;
        // Eating done, fall through to derived state
    }

    unsigned long inactiveMs = now - lastSerialMs;
    bool activeLast5 = inactiveMs < 5UL * 60 * 1000;
    bool inactive20  = inactiveMs >= 20UL * 60 * 1000;

    if (hunger > 80.0f)                          return CS_STARVING;
    if (hunger > 60.0f)                          return CS_UNDERFED;
    if (hunger > 40.0f && inactive20)            return CS_HUNGRY;
    if (hunger >= 20.0f)                         return CS_NEUTRAL;
    if (hunger < 20.0f && activeLast5)           return CS_HAPPY;
    return CS_NEUTRAL;
}

// ---------------------------------------------------------------------------
// Eye rect
// ---------------------------------------------------------------------------
struct EyeRect { int x, y, w, h; };
struct EyeFrame {
    EyeRect left, right;
    const char* sub;
};

// ---------------------------------------------------------------------------
// Compute eyes per state
// ---------------------------------------------------------------------------
static EyeFrame computeEyes(unsigned long t) {
    EyeFrame f;
    f.sub = nullptr;

    int lx = EYE_CX - EYE_EDGE_GAP / 2 - EYE_W;
    int rx = EYE_CX + EYE_EDGE_GAP / 2;
    int ey = EYE_CY - EYE_H / 2;

    switch (currentState) {

        case CS_HAPPY: {
            // Large tall eyes, alternate bounce, happy blink every ~3s
            int h = EYE_H + 10;
            int bounce = (int)(7.0f * sinf((float)t / 180.0f));
            int baseY = EYE_CY - h / 2;
            // Blink
            int cycle = t % 3000;
            if (cycle >= 2800 && cycle < 2900) {
                h = 3;
                baseY = EYE_CY - h / 2;
                bounce = 0;
            }
            f.left  = {lx, baseY + bounce, EYE_W, h};
            f.right = {rx, baseY - bounce, EYE_W, h};
            break;
        }

        case CS_NEUTRAL: {
            // Normal eyes, slow look left/right, blink every 4s
            int sway = (int)(6.0f * sinf((float)t / 600.0f));
            int h = EYE_H;
            int cycle = t % 4000;
            int yOff = 0;
            if (cycle >= 3700 && cycle < 3800) {
                h = 2; yOff = (EYE_H - h) / 2;
            } else if (cycle >= 3800 && cycle < 3880) {
                int p = cycle - 3800;
                h = 2 + (EYE_H - 2) * p / 80;
                yOff = (EYE_H - h) / 2;
            }
            f.left  = {lx + sway, ey + yOff, EYE_W, h};
            f.right = {rx + sway, ey + yOff, EYE_W, h};
            break;
        }

        case CS_HUNGRY: {
            // Eyes shift restlessly side to side, faster
            int sway = (int)(10.0f * sinf((float)t / 200.0f));
            int jy = (int)(3.0f * sinf((float)t / 300.0f));
            f.left  = {lx + sway, ey + jy, EYE_W, EYE_H};
            f.right = {rx + sway, ey - jy, EYE_W, EYE_H};
            break;
        }

        case CS_UNDERFED: {
            // Droop low, asymmetric heights, slow sad blink
            int lh = EYE_H - 16;
            int rh = EYE_H - 22;
            int droop = 12;
            int ly = EYE_CY - lh / 2 + droop;
            int ry = EYE_CY - rh / 2 + droop + 2;
            // Slow blink every 5s
            int cycle = t % 5000;
            if (cycle >= 4700 && cycle < 4900) {
                lh = 2; rh = 2;
                ly = EYE_CY + droop;
                ry = EYE_CY + droop + 2;
            }
            f.left  = {lx, ly, EYE_W, lh};
            f.right = {rx, ry, EYE_W, rh};
            break;
        }

        case CS_STARVING: {
            // Nearly closed, tremble, occasional twitch
            int h = 3;
            int baseY = EYE_CY - h / 2 + 8;
            int tremble = rng(-1, 1);
            // Twitch: briefly open one eye every ~4s
            int cycle = t % 4000;
            int lh = h, rh = h;
            if (cycle >= 3600 && cycle < 3750) {
                lh = 14;
                baseY = EYE_CY - 7 + 8;
            }
            f.left  = {lx + tremble, baseY, EYE_W, lh};
            f.right = {rx - tremble, baseY, EYE_W, rh};
            break;
        }

        case CS_EATING: {
            // Eyes wide open max height, quick bounce
            int h = EYE_H + 14;
            int bounce = (int)(5.0f * sinf((float)t / 80.0f));
            int baseY = EYE_CY - h / 2;
            f.left  = {lx, baseY + bounce, EYE_W, h};
            f.right = {rx, baseY + bounce, EYE_W, h};
            // nom nom text
            int nom = (t / 400) % 3;
            switch (nom) {
                case 0: f.sub = "nom";     break;
                case 1: f.sub = "nom nom"; break;
                case 2: f.sub = "NOM";     break;
            }
            break;
        }

        case CS_WAITING: {
            // Escalation stages based on how long we've been waiting
            unsigned long waitDur = millis() - waitingStartMs;
            int stage = 0;
            if (waitDur > 60000) stage = 2;        // >1min: impatient
            else if (waitDur > 30000) stage = 1;   // >30s: more insistent

            if (stage == 0) {
                // Stage 0: eyes look to one side, gentle sway, occasional glance
                int look = (int)(12.0f * sinf((float)t / 800.0f));
                int glance = ((t / 3000) % 5 == 0) ? -look * 2 : look;
                f.left  = {lx + glance, ey, EYE_W, EYE_H};
                f.right = {rx + glance, ey, EYE_W, EYE_H};
                f.sub = "...";
            } else if (stage == 1) {
                // Stage 1: eyes bounce impatiently, looking at user
                int bounce = (int)(4.0f * fabsf(sinf((float)t / 200.0f)));
                int look = 10;  // looking to the side (toward user)
                f.left  = {lx + look, ey - bounce, EYE_W, EYE_H};
                f.right = {rx + look, ey - bounce, EYE_W, EYE_H};
                f.sub = "hey!";
            } else {
                // Stage 2: frantic bouncing, wide eyes
                int h = EYE_H + 8;
                int bounce = (int)(6.0f * sinf((float)t / 100.0f));
                int shake = ((t / 60) % 2 == 0) ? -3 : 3;
                f.left  = {lx + shake, EYE_CY - h / 2 + bounce, EYE_W, h};
                f.right = {rx + shake, EYE_CY - h / 2 - bounce, EYE_W, h};
                f.sub = "HEY!!";
            }
            break;
        }
    }

    return f;
}

// ---------------------------------------------------------------------------
// Draw frame
// ---------------------------------------------------------------------------
static void drawFrame() {
    EyeFrame f = computeEyes(animTimeMs);

    canvas.fillSprite(COL_BG);

    if (f.left.w > 0 && f.left.h > 0)
        canvas.fillRect(f.left.x, f.left.y, f.left.w, f.left.h, COL_EYE);
    if (f.right.w > 0 && f.right.h > 0)
        canvas.fillRect(f.right.x, f.right.y, f.right.w, f.right.h, COL_EYE);

    if (f.sub) {
        canvas.setTextDatum(lgfx::top_center);
        canvas.setTextColor(COL_EYE, COL_BG);
        canvas.setFont(&fonts::AsciiFont8x16);
        canvas.setTextSize(2, 2);
        canvas.drawString(f.sub, SCREEN_W / 2, EYE_CY + 40);
    }

    // Debug overlay
    if (debugMode) {
        canvas.setTextDatum(lgfx::bottom_center);
        canvas.setTextColor(COL_EYE, COL_BG);
        canvas.setFont(&fonts::AsciiFont8x16);
        canvas.setTextSize(1, 1);
        char dbg[48];
        snprintf(dbg, sizeof(dbg), "%s  hunger:%.0f", stateName(currentState), hunger);
        canvas.drawString(dbg, SCREEN_W / 2, SCREEN_H - 2);
    }

    canvas.pushSprite(0, 0);
}

// ---------------------------------------------------------------------------
// Process serial JSON
// ---------------------------------------------------------------------------
static void processLine(const char* line, unsigned long now) {
    JsonDocument doc;
    if (deserializeJson(doc, line)) return;

    // Debug toggle
    if (doc["debug"].is<bool>()) {
        debugMode = doc["debug"].as<bool>();
    }

    // Check if this is a "waiting" signal
    const char* stateStr = nullptr;
    if (doc["state"].is<const char*>()) {
        stateStr = doc["state"].as<const char*>();
    }

    if (stateStr && strcmp(stateStr, "waiting") == 0) {
        // Start waiting delay — don't show yet, just remember
        if (!waitingPending && currentState != CS_WAITING) {
            waitingPending = true;
            waitingRecvMs = now;
        }
        // Don't feed on waiting signals
        return;
    }

    // Any other valid JSON = feeding, cancel waiting
    waitingPending = false;
    if (currentState == CS_WAITING) {
        // Exit waiting
        currentState = CS_NEUTRAL;
        needsRedraw = true;
    }

    hunger -= 15.0f;
    if (hunger < 0.0f) hunger = 0.0f;

    lastSerialMs = now;

    // Enter eating state
    preEatingState = currentState;
    currentState = CS_EATING;
    eatingStartMs = now;
    {
        unsigned long cooldown = (hunger < 10.0f) ? 0 : (hunger < 50.0f) ? 30000 : 120000;
        if ((now - lastEatSoundMs) >= cooldown) {
            lastEatSoundMs = now;
            soundEating();
        }
    }
    needsRedraw = true;
}

// ---------------------------------------------------------------------------
// Ambient sounds (non-blocking, check in loop)
// ---------------------------------------------------------------------------
static void ambientTick(unsigned long now) {
    if (melodyLen > 0 || buzzerActive) return;  // don't interrupt

    unsigned long interval = 0;
    switch (currentState) {
        case CS_HUNGRY:   interval = 5UL * 60 * 1000; break;
        case CS_UNDERFED: interval = 2UL * 60 * 1000; break;
        case CS_STARVING: {
            // Escalate: 30s at hunger=80, down to 10s at hunger=100
            float t = (hunger - 80.0f) / 20.0f;
            if (t < 0) t = 0;
            if (t > 1) t = 1;
            interval = (unsigned long)(30000 - 20000 * t);
            break;
        }
        case CS_WAITING: {
            // Waiting has its own interval logic
            unsigned long waitDur = now - waitingStartMs;
            int stage = 0;
            if (waitDur > 60000) stage = 2;
            else if (waitDur > 30000) stage = 1;
            interval = (stage == 0) ? 15000 : (stage == 1) ? 10000 : 5000;
            break;
        }
        default: return;
    }

    if ((now - lastAmbientMs) < interval) return;
    lastAmbientMs = now;

    switch (currentState) {
        case CS_HUNGRY: {
            static const Note m[] = {{330,120}};  // E4
            melodyStart(m, 1);
            break;
        }
        case CS_UNDERFED: {
            static const Note m[] = {{294,80},{262,80}};  // D4-C4
            melodyStart(m, 2);
            break;
        }
        case CS_STARVING: {
            static const Note m[] = {{165,200},{0,300},{165,200}};  // E3 heartbeat
            melodyStart(m, 3);
            break;
        }
        case CS_WAITING: {
            unsigned long waitDur = now - waitingStartMs;
            int stage = 0;
            if (waitDur > 60000) stage = 2;
            else if (waitDur > 30000) stage = 1;
            soundWaitingNudge(stage);
            break;
        }
        default: break;
    }
}

// ---------------------------------------------------------------------------
// Frame interval per state
// ---------------------------------------------------------------------------
static unsigned long frameInterval() {
    switch (currentState) {
        case CS_HAPPY:    return 40;
        case CS_NEUTRAL:  return 50;
        case CS_HUNGRY:   return 40;
        case CS_UNDERFED: return 80;
        case CS_STARVING: return 60;
        case CS_EATING:   return 30;
        case CS_WAITING:  return 40;
    }
    return 50;
}

// ---------------------------------------------------------------------------
// Setup & Loop
// ---------------------------------------------------------------------------
void setup() {
    Serial.begin(115200);
    buzzerSetup();
    pinMode(BOOT_BTN_PIN, INPUT_PULLUP);

    tft.init();
    tft.setRotation(5);
    tft.setBrightness(255);
    tft.fillScreen(COL_BG);

    canvas.createSprite(SCREEN_W, SCREEN_H);
    canvas.setColorDepth(16);

    unsigned long now = millis();
    bootMs          = now;
    lastMidnightMs  = now;
    lastSerialMs    = now;
    lastHungerTickMs = now;
    lastFrameMs     = now;
    lastAmbientMs   = now;
    animTimeMs      = 0;
    needsRedraw     = true;
}

void loop() {
    unsigned long now = millis();

    // --- Buzzer tick (non-blocking melody/tone) ---
    buzzerTick(now);

    // --- Midnight reset ---
    if ((now - lastMidnightMs) >= DAY_MS) {
        hunger = 50.0f;
        lastMidnightMs = now;
    }

    // --- Hunger tick: +3.0 every 60 seconds ---
    if ((now - lastHungerTickMs) >= 60000UL) {
        lastHungerTickMs = now;
        hunger += 3.0f;
        if (hunger > 100.0f) hunger = 100.0f;
    }

    // --- Read serial ---
    while (Serial.available()) {
        char c = Serial.read();
        if (c == '\n' || c == '\r') {
            if (serialBufPos > 0) {
                serialBuf[serialBufPos] = '\0';
                processLine(serialBuf, now);
                serialBufPos = 0;
            }
        } else if (serialBufPos < (int)sizeof(serialBuf) - 1) {
            serialBuf[serialBufPos++] = c;
        }
    }

    // --- Waiting delay: activate after 30s ---
    if (waitingPending && (now - waitingRecvMs) >= WAITING_DELAY_MS) {
        waitingPending = false;
        if (currentState != CS_EATING) {
            currentState = CS_WAITING;
            waitingStartMs = now;
            soundWaitingNudge(0);
            lastAmbientMs = now;
            needsRedraw = true;
        }
    }

    // --- Derive state from hunger (skip if waiting or eating) ---
    CState derived = (currentState == CS_WAITING)
                     ? currentState : deriveState(now);
    if (derived != currentState) {
        prevState = currentState;
        currentState = derived;
        playTransitionSound(currentState);
        needsRedraw = true;
    }

    // --- Ambient sounds ---
    ambientTick(now);

    // --- Boot button: toggle debug ---
    if (digitalRead(BOOT_BTN_PIN) == LOW) {
        unsigned long btnStart = now;
        while (digitalRead(BOOT_BTN_PIN) == LOW && (millis() - btnStart) < 2000) {}
        unsigned long held = millis() - btnStart;
        if (held < 1000) {
            // Short press: feed (for testing)
            hunger -= 15.0f;
            if (hunger < 0.0f) hunger = 0.0f;
            currentState = CS_EATING;
            eatingStartMs = millis();
            {
                unsigned long cooldown = (hunger < 10.0f) ? 0 : (hunger < 50.0f) ? 30000 : 120000;
                if ((millis() - lastEatSoundMs) >= cooldown) {
                    lastEatSoundMs = millis();
                    soundEating();
                }
            }
        } else {
            // Long press: toggle debug
            debugMode = !debugMode;
        }
        needsRedraw = true;
    }

    // --- Animation tick ---
    unsigned long elapsed = now - lastFrameMs;
    if (elapsed >= frameInterval()) {
        lastFrameMs = now;
        animTimeMs += elapsed;
        needsRedraw = true;
    }

    // --- Redraw ---
    if (needsRedraw) {
        needsRedraw = false;
        drawFrame();
    }
}

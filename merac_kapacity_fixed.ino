// merac_kapacity_fixed.ino – opravená a vyčistená verzia merača kapacity akumulátora
// Zapojenie, adresy, shunt aj polarita LED sú ZACHOVANÉ podľa pôvodného (funkčného) hardvéru.
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Fonts/FreeSans12pt7b.h>   // OPRAVA: ponechaný len použitý font (ostatné zbytočne zaberali flash)
#include <Adafruit_INA228.h>        // Knižnica pre INA228 moduly

// OLED definície
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_RESET    -1
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);

// Piny – meranie U a I je cez I2C INA228
#define START_STOP_PIN   13   // tlačidlo štart/stop
#define RESET_PIN        15   // reset tlačidlo
#define OFFVOLTAGE_PIN   32   // potenciometer Uoff (analógové čítanie, ADC1)
#define DISCHARGE_PIN    12   // výstup na spínanie vybíjania

// OPRAVA: LED_BUILTIN nie je definované pre všetky dosky ESP32
#ifndef LED_BUILTIN
#define LED_BUILTIN 2
#endif
// Polarita LED ponechaná podľa originálu: HIGH = vypnutá, LOW = svieti (vybíja)
#define LED_OFF  HIGH
#define LED_ON   LOW

// Inštancie INA228 modulov
// OPRAVA komentára: napäťový INA228 má adresu 0x41 (65), prúdový INA228 adresu 0x45 (69)
#define INA_VOLTAGE_ADDR 0x41
#define INA_CURRENT_ADDR 0x45
#define OLED_ADDR        0x3C
#define CURRENT_SHUNT_RESISTOR 0.0002  // Hodnota shunt rezistora v Ohmoch 200µOhm
#define MAX_EXPECTED_CURRENT   204.8   // Max očakávaný prúd v Ampéroch 204,8A

Adafruit_INA228 ina_voltage;  // INA228 pre meranie napätia (bus voltage)
Adafruit_INA228 ina_current;  // INA228 pre meranie prúdu (cez shunt)

// Premenné pre stopky
unsigned long startTime    = 0;
unsigned long pausedTime   = 0;
bool          isRunning    = false;
bool          vybijanie    = false;
bool          finishedByAutoStop = false;  // OPRAVA: true po autostope → OLED ukáže "KONIEC."
bool          oledOk       = false;        // OPRAVA: OLED je neblokujúci a inicializuje sa ako prvý

// Meracie premenné
float  voltage    = 0.0;
float  current    = 0.0;
float  offvoltage = 0.0;
double energyWh   = 0.0;
double energyAh   = 0.0;
unsigned long lastUpdateTime = 0;

// Filtrované hodnoty (pre extra vyhladzovanie)
float filtered_voltage = 0.0;
float filtered_current = 0.0;
bool  filterInitialized = false;   // OPRAVA: namiesto krehkého testu filtered_voltage == 0.0
const float alpha = 0.15f;         // Hodnota pre exponenciálny filter (0.1-0.3)

// Konštanty
const float OFFVOLTAGEMIN = 2.5f;
const float OFFVOLTAGEMAX = 30.0f;
const float HYST          = 0.08f;          // hysterézia 80 mV
const unsigned long MEAS_PERIOD_MS = 100;   // perióda merania a integrácie
const unsigned long DEBOUNCE_MS    = 40;    // OPRAVA: neblokujúci debounce

// ── Neblokujúci debounce tlačidla (aktívne LOW) ──────────────────
struct Button {
  uint8_t pin;
  bool stable;            // ustálený stav
  bool lastRaw;           // posledné surové čítanie
  unsigned long changedAt;
};
Button btnStartStop = {START_STOP_PIN, HIGH, HIGH, 0};
Button btnReset     = {RESET_PIN,      HIGH, HIGH, 0};

// Vráti true práve raz pri ustálenej hrane HIGH→LOW (stlačenie)
bool buttonPressed(Button &b, unsigned long now) {
  bool raw = digitalRead(b.pin);
  if (raw != b.lastRaw) { b.lastRaw = raw; b.changedAt = now; }
  if ((now - b.changedAt) >= DEBOUNCE_MS && raw != b.stable) {
    b.stable = raw;
    return b.stable == LOW;
  }
  return false;
}

// OPRAVA: priemer 16 vzoriek ADC bez min a max (14 stredných) – Uoff nekmitá
float readOffVoltage() {
  int mn = 4095, mx = 0;
  long sum = 0;
  for (int i = 0; i < 16; i++) {
    int v = analogRead(OFFVOLTAGE_PIN);
    sum += v;
    if (v < mn) mn = v;
    if (v > mx) mx = v;
  }
  float adc = (float)(sum - mn - mx) / 14.0f;
  return OFFVOLTAGEMIN + (OFFVOLTAGEMAX - OFFVOLTAGEMIN) * (adc / 4095.0f);
}

void setLoad(bool on) {
  digitalWrite(DISCHARGE_PIN, on ? HIGH : LOW);
  digitalWrite(LED_BUILTIN,   on ? LED_ON : LED_OFF);
}

// Zobrazí chybu na Seriali aj na OLED (ak funguje) a zastaví program
void fatalError(const __FlashStringHelper *msg, const char *oledLine) {
  Serial.println(msg);
  setLoad(false);
  if (oledOk) {
    display.clearDisplay();
    display.setFont();
    display.setTextSize(1);
    display.setCursor(0, 0);
    display.println(F("CHYBA:"));
    display.println(oledLine);
    display.println(F("Skontroluj zapojenie"));
    display.println(F("a adresu I2C."));
    display.display();
  }
  while (true) delay(1000);   // zastav program (záťaž ostáva vypnutá)
}

// Formát s automatickou jednotkou m / – / k
// OPRAVA: striktne < 1.0, takže 1.00 sa vypíše ako "1.00Wh" a nie "1000.00mWh" (pretečenie riadku)
void printAuto(char prefix, double value, const char *unit) {
  double a = fabs(value);
  if (a >= 1000.0)   display.printf("%c:%.2fk%s", prefix, a / 1000.0, unit);
  else if (a < 1.0)  display.printf("%c:%.2fm%s", prefix, a * 1000.0, unit);
  else               display.printf("%c:%.2f%s",  prefix, a, unit);
}

void setup() {
  Serial.begin(115200);

  // Rýchlejší I2C pre OLED a INA228
  Wire.begin();
  Wire.setClock(400000);

  pinMode(START_STOP_PIN, INPUT_PULLUP);
  pinMode(RESET_PIN,      INPUT_PULLUP);
  pinMode(LED_BUILTIN,    OUTPUT);
  pinMode(DISCHARGE_PIN,  OUTPUT);
  setLoad(false);                    // VYB a LED vypnuté na začiatku

  // OPRAVA: OLED sa inicializuje ako prvý, aby mohol zobraziť chyby INA228
  oledOk = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  if (!oledOk) Serial.println(F("SSD1306 allocation failed"));

  // Inicializácia napäťového INA228 (0x41)
  if (!ina_voltage.begin(INA_VOLTAGE_ADDR)) {
    fatalError(F("Nepodarilo sa nájsť INA228 pre napätie (0x41)!"), "INA228 U 0x41");
  }
  ina_voltage.setAveragingCount(INA228_COUNT_16);             // 16 vzoriek
  ina_voltage.setVoltageConversionTime(INA228_TIME_1052_us);  // 1052 us

  // Inicializácia prúdového INA228 (0x45)
  if (!ina_current.begin(INA_CURRENT_ADDR)) {
    fatalError(F("Nepodarilo sa nájsť INA228 pre prúd (0x45)!"), "INA228 I 0x45");
  }
  ina_current.setShunt(CURRENT_SHUNT_RESISTOR, MAX_EXPECTED_CURRENT);
  ina_current.setAveragingCount(INA228_COUNT_16);
  ina_current.setCurrentConversionTime(INA228_TIME_1052_us);

  if (oledOk) {
    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(0, 0);
    display.println(F("Merac kapacity aku"));
    display.display();
  }
  delay(1500);

  offvoltage = readOffVoltage();
  lastUpdateTime = millis();
}

void loop() {
  unsigned long now = millis();

  // ── Tlačidlá – OPRAVA: neblokujúci debounce (40 ms), bez delay(200) ──
  if (buttonPressed(btnStartStop, now)) {
    if (isRunning) {                 // ručná pauza
      pausedTime = now - startTime;
      isRunning = false;
    } else {                         // štart / pokračovanie
      startTime = now - pausedTime;
      isRunning = true;
      finishedByAutoStop = false;
      // OPRAVA: po štarte je záťaž zapnutá; vypne ju až pokles pod Uoff − 80 mV
      // (predtým test okamžite skončil, ak bolo U v pásme hysterézie Uoff ± 80 mV)
      vybijanie = true;
      setLoad(true);
    }
  }

  // Reset (len keď nie je beh)
  if (buttonPressed(btnReset, now) && !isRunning) {
    startTime  = 0;
    pausedTime = 0;
    energyWh   = 0.0;
    energyAh   = 0.0;
    finishedByAutoStop = false;
    filterInitialized  = false;      // OPRAVA: filter sa po RESET znovu inicializuje
  }

  // Nastavenie Uoff (len keď nie je beh)
  if (!isRunning) offvoltage = readOffVoltage();

  // ── Aktualizácia meraní + integrácia každých ~100 ms ──
  unsigned long deltaTimeMs = now - lastUpdateTime;
  if (deltaTimeMs >= MEAS_PERIOD_MS) {
    voltage = ina_voltage.getBusVoltage_V();                 // V
    current = fabsf(ina_current.getCurrent_mA() / 1000.0f);  // A, absolútna hodnota

    // Exponenciálny filter
    if (!filterInitialized) {
      filtered_voltage = voltage;
      filtered_current = current;
      filterInitialized = true;
    } else {
      filtered_voltage = alpha * voltage + (1.0f - alpha) * filtered_voltage;
      filtered_current = alpha * current + (1.0f - alpha) * filtered_current;
    }

    // Integrácia len ak beží test – z filtrovaných hodnôt
    if (isRunning) {
      double dt_h = (deltaTimeMs / 1000.0) / 3600.0;
      energyWh += (double)filtered_voltage * filtered_current * dt_h;
      energyAh += (double)filtered_current * dt_h;

      // Hysterézia 80 mV: opätovné zapnutie nad Uoff + 80 mV, vypnutie pod Uoff − 80 mV.
      // OPRAVA komentára: autostop je vždy aktívny (vypnutie nad 29,9 V v kóde nikdy nebolo).
      if      (filtered_voltage >= offvoltage + HYST) vybijanie = true;
      else if (filtered_voltage <  offvoltage - HYST) vybijanie = false;

      if (vybijanie) {
        setLoad(true);
      } else {                       // Autostop
        pausedTime = now - startTime;
        isRunning = false;
        finishedByAutoStop = true;   // OPRAVA: OLED zobrazí "KONIEC."
      }
    }
    lastUpdateTime = now;
  }

  // Ak nie je beh → vypnúť vybíjanie
  if (!isRunning) {
    vybijanie = false;
    setLoad(false);
  }

  // ── Výpočet uplynutého času ──
  unsigned long elapsedMs = isRunning ? (now - startTime) : pausedTime;
  unsigned long seconds = elapsedMs / 1000;
  unsigned long minutes = seconds / 60;
  unsigned long hours   = minutes / 60;
  seconds %= 60;
  minutes %= 60;
  if (hours > 99) hours = 99;        // OPRAVA: čas sa neroztiahne mimo displeja (max 99:59:59)

  if (!oledOk) { delay(30); return; }

  // ── Zobrazenie na OLED (rozloženie bez zmeny) ──
  display.clearDisplay();

  // Čas veľkým fontom
  display.setFont(&FreeSans12pt7b);
  display.setTextSize(1);
  display.setCursor(10, 18);
  display.printf("%02lu:%02lu:%02lu", hours, minutes, seconds);

  // Späť na default font
  display.setFont();
  display.setTextSize(1);

  // Ľavý stĺpec
  display.setCursor(0, 25);
  display.printf("U:%.1fV", filtered_voltage);
  display.setCursor(0, 35);
  display.printf("I:%.1fA", filtered_current);
  display.setCursor(58, 55);
  display.printf("Uoff:%.1fV", offvoltage);

  // Pravý stĺpec
  display.setCursor(58, 25);
  printAuto('E', energyWh, "Wh");
  display.setCursor(58, 35);
  printAuto('C', energyAh, "Ah");
  display.setCursor(58, 45);
  printAuto('P', (double)filtered_voltage * filtered_current, "W");

  // Stav
  display.setCursor(0, 55);
  if (vybijanie)               display.print(F("VYBIJA"));
  else if (finishedByAutoStop) display.print(F("KONIEC."));   // OPRAVA: po autostope
  else                         display.print(F("STOP"));      // ručná pauza / nečinnosť
  display.display();

  delay(30);   // krátke oneskorenie slučky
}

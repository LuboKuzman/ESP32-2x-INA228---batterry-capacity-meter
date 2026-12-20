#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Fonts/FreeSansBold9pt7b.h>
#include <Fonts/FreeSans9pt7b.h>
#include <Fonts/FreeMonoBold9pt7b.h>
#include <Fonts/FreeSansBold12pt7b.h>
#include <Fonts/FreeSans12pt7b.h>
#include <Adafruit_INA228.h>  // Pridaná knižnica pre INA228 moduly

// OLED definície
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_RESET    -1
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);

// Piny - odstránené VOLTAGE_PIN a CURRENT_PIN, pretože meranie je teraz cez I2C INA228
#define START_STOP_PIN   13   // tlačidlo štart/stop
#define RESET_PIN        15   // reset tlačidlo
#define OFFVOLTAGE_PIN   32   // potenciometer Uoff (stále analógové čítanie)
#define DISCHARGE_PIN    12   // výstup na spínanie vybíjania

// Inštancie INA228 modulov
// Predpokladáme, že jeden modul (pre prúd) má I2C adresu 0x40 (default), druhý (pre napätie) má 0x41
// (upravte podľa vašej konfigurácie jumperov na breakout boarde, napr. Adafruit má A0/A1 jumpers)
// Ak máte iné adresy, zmeňte ich tu.
// Pre current INA: nastavte shunt resistor hodnotu (napr. 0.1 Ohm) a max očakávaný prúd (napr. 3.2A pre +/-163mV range)
#define CURRENT_SHUNT_RESISTOR 0.0002  // Hodnota shunt rezistora v Ohmoch 200µOhm
#define MAX_EXPECTED_CURRENT   204.8  // Max očakávaný prúd v Ampéroch 204,8A

Adafruit_INA228 ina_voltage;  // INA228 pre meranie napätia (bus voltage)
Adafruit_INA228 ina_current;  // INA228 pre meranie prúdu (cez shunt)

// Premenné pre stopky
unsigned long startTime    = 0;
unsigned long pausedTime   = 0;
bool          isRunning    = false;
bool          vybijanie    = false;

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
const float alpha = 0.15;  // Hodnota pre exponenciálny filter (0.1-0.3)

// Konštanty
// Odstránené konštanty pre ADC, pretože teraz používame INA228
const float OFFVOLTAGEMIN = 2.5; 
const float OFFVOLTAGEMAX = 30.0;

void setup() {
  Serial.begin(115200);

  // Rýchlejší I2C pre OLED a INA228
  Wire.begin();
  Wire.setClock(400000);

  pinMode(START_STOP_PIN, INPUT_PULLUP);
  pinMode(RESET_PIN,      INPUT_PULLUP);
  pinMode(LED_BUILTIN,    OUTPUT);
  digitalWrite(LED_BUILTIN, HIGH);  // LED vypnutá na začiatku
  pinMode(DISCHARGE_PIN,    OUTPUT);
  digitalWrite(DISCHARGE_PIN, LOW);  // VYB vypnutá na začiatku

// Inicializácia INA228 modulov
// Najprv inicializujeme voltage INA - begin() inicializuje I2C komunikáciu = adresa je 65
if (!ina_voltage.begin(0x41)) {
  Serial.println(F("Nepodarilo sa nájsť INA228 pre napätie! Skontrolujte zapojenie/adresu."));
  while (1);  // Zastav program ak chyba
}
// Nastavenie priemerovania pre voltage INA (16 vzoriek pre lepšiu presnosť)
ina_voltage.setAveragingCount(INA228_COUNT_16);
// Nastavenie času konverzie (voliteľné, default je OK, ale pre príklad nastavíme na 1052us pre voltage)
ina_voltage.setVoltageConversionTime(INA228_TIME_1052_us);

// Inicializujeme current INA = adresa je 69
if (!ina_current.begin(0x45)) {
  Serial.println(F("Nepodarilo sa nájsť INA228 pre prúd! Skontrolujte zapojenie/adresu."));
  while (1);
}
// Pre current INA musíme nastaviť shunt rezistor a max prúd pre správny výpočet
ina_current.setShunt(CURRENT_SHUNT_RESISTOR, MAX_EXPECTED_CURRENT);
// Nastavenie priemerovania (16 vzoriek)
ina_current.setAveragingCount(INA228_COUNT_16);
// Nastavenie času konverzie pre current (napr. 1052us)
ina_current.setCurrentConversionTime(INA228_TIME_1052_us);

  // Inicializácia OLED displeja
  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    Serial.println(F("SSD1306 allocation failed"));
    for(;;);
  }

  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 0);
  display.println(F("Merac kapacity aku"));
  display.display();
  delay(1500);

  lastUpdateTime = millis();
}

void loop() {
  // ────────────────────────────────────────────────
  // Čítanie tlačidiel + debounce (bez zmeny)
  static bool lastStartStopState = HIGH;
  static bool lastResetState     = HIGH;

  bool currentStartStop = digitalRead(START_STOP_PIN);
  bool currentReset     = digitalRead(RESET_PIN);

  // Štart / Stop
  if (currentStartStop == LOW && lastStartStopState == HIGH) {
    if (isRunning) {
      pausedTime = millis() - startTime;
      isRunning = false;
    } else {
      startTime = millis() - pausedTime;
      isRunning = true;
    }
    delay(200);  // debounce
  }
  lastStartStopState = currentStartStop;

  // Reset (len keď nie je beh)
  if (currentReset == LOW && lastResetState == HIGH && !isRunning) {
    startTime  = 0;
    pausedTime = 0;
    isRunning  = false;
    energyWh   = 0.0;
    energyAh   = 0.0;
    delay(200);
  }
  lastResetState = currentReset;

  // ────────────────────────────────────────────────
  unsigned long currentTime = millis();
  unsigned long deltaTimeMs = currentTime - lastUpdateTime;

  // Nastavenie Uoff (len keď nie je beh) - stále analógové, bez zmeny
  if (!isRunning) {
    int adc = analogRead(OFFVOLTAGE_PIN);
    offvoltage = OFFVOLTAGEMIN +
                 (OFFVOLTAGEMAX - OFFVOLTAGEMIN) * (adc / 4095.0f);
  }

  // ────────────────────────────────────────────────
  // Aktualizácia meraní + integrácia len každých ~100 ms
  if (deltaTimeMs >= 100) {
    // Meranie napätia z voltage INA228 - getBusVoltage_V() vracia Volty
    // Žiadne priemerovanie v kóde, pretože INA robí averaging interne
    voltage = ina_voltage.getBusVoltage_V();

    // Meranie prúdu z current INA228 - getCurrent_mA() vracia mA, delíme /1000 na A
    // Berieme absolútnu hodnotu, ako v origináli (pre vybíjanie je prúd pozitívny)
    current = abs(ina_current.getCurrent_mA() / 1000.0);

    // Exponenciálny filter na hodnoty (bez zmeny)
    if (filtered_voltage == 0.0) {  // Prvé spustenie
      filtered_voltage = voltage;
      filtered_current = current;
    } else {
      filtered_voltage = alpha * voltage + (1 - alpha) * filtered_voltage;
      filtered_current = alpha * current + (1 - alpha) * filtered_current;
    }

    // Integrácia len ak beží test – používame filtrované hodnoty (bez zmeny)
    if (isRunning) {
      float power = filtered_voltage * filtered_current;
      double dWh = power   * (deltaTimeMs / 1000.0) / 3600.0;
      double dAh = filtered_current * (deltaTimeMs / 1000.0) / 3600.0;

      energyWh += dWh;
      energyAh += dAh;

      // Hysterezia 80 mV – používame filtrované (bez zmeny)
      // Ak je nastavené Uoff viac ako 29,9V funkcia autostop v cykle vybíjania je deaktivovaná !!
      const float hyst = 0.08f;
      //if      ((filtered_voltage >= offvoltage + hyst) || ( offvoltage >= 29.9 )) vybijanie = true;
      // pôvodný riadok automatiky vypínania   
      if      (filtered_voltage >= offvoltage + hyst) vybijanie = true;
      else if (filtered_voltage <  offvoltage - hyst ) vybijanie = false;

      digitalWrite(DISCHARGE_PIN, vybijanie ? HIGH : LOW);
      digitalWrite(LED_BUILTIN,   vybijanie ? LOW  : HIGH);

      // Autostop
      if (!vybijanie) {
        pausedTime = millis() - startTime;
        isRunning = false;
        digitalWrite(DISCHARGE_PIN, LOW);
        digitalWrite(LED_BUILTIN, HIGH);
        vybijanie = false;
      }
    }

    lastUpdateTime = currentTime;
  }

  // Ak nie je beh → vypnúť vybíjanie (bez zmeny)
  if (!isRunning) {
    digitalWrite(DISCHARGE_PIN, LOW);
    digitalWrite(LED_BUILTIN,   HIGH);
    vybijanie = false;
  }

  // ────────────────────────────────────────────────
  // Výpočet uplynutého času na zobrazenie (bez zmeny)
  unsigned long elapsedMs = isRunning ? (millis() - startTime) : pausedTime;
  unsigned long seconds = elapsedMs / 1000;
  unsigned long minutes = seconds / 60;
  unsigned long hours   = minutes / 60;
  seconds %= 60;
  minutes %= 60;

  // ────────────────────────────────────────────────
  // Zobrazenie na OLED – používame filtrované hodnoty (bez zmeny)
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
  double absEnergyWh = abs(energyWh);
  if (absEnergyWh >= 1000.0) display.printf("E:%.2fkWh", absEnergyWh / 1000.0);
  else if (absEnergyWh <= 1.0) display.printf("E:%.2fmWh", absEnergyWh * 1000.0);
  else display.printf("E:%.2fWh", absEnergyWh);

  display.setCursor(58, 35);
  double absEnergyAh = abs(energyAh);
  if (absEnergyAh >= 1000.0) display.printf("C:%.2fkAh", absEnergyAh / 1000.0);
  else if (absEnergyAh <= 1.0) display.printf("C:%.2fmAh", absEnergyAh * 1000.0);
  else display.printf("C:%.2fAh", absEnergyAh);

  // Pridanie P (aktuálny výkon) do riadku s Uoff (pravý stĺpec na y=45)
  float powerW = filtered_voltage * filtered_current;
  double absPowerW = abs(powerW);
  display.setCursor(58, 45);  
  if (absPowerW >= 1000.0) display.printf("P:%.2fkW", absPowerW / 1000.0);
  else if (absPowerW <= 1.0) display.printf("P:%.2fmW", absPowerW * 1000.0);
  else display.printf("P:%.2fW", absPowerW);

  // Stav posunutý nižšie
  display.setCursor(0, 55);   
  if (vybijanie) {
    display.printf("VYBIJA");
  } else if (isRunning) {
    display.printf("KONIEC.");
  } else {
    display.printf("STOP");
  }
  display.display();

  delay(30);   // menšie oneskorenie – loop môže bežať častejšie
}

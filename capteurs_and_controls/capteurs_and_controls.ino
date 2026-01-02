#include <DHT.h>
#include <DHT_U.h>
#include <Adafruit_SGP30.h>
#include <Wire.h>

// --- Déclarations pour la gestion sécurisée des interruptions ---
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

// Définir le GPIO de sortie PWM pour le contrôle du ventilateur
const int fanPWMPin = 5;
const int fanTachPin = 4; // GPIO pour la broche tachymétrique (RPM)
const int relaiFan = 3;

// --- Variables Volatiles (modifiées par l'interruption) ---
volatile unsigned long lastPulseTime = 0;
volatile unsigned long pulseInterval = 0;
volatile bool newPulseDetected = false;

// --- Constantes pour le calcul du RPM ---
const float pulsesPerRevolution = 2.0;

// Paramètres PWM
const int freq = 25000;
const int ledChannel = 0;
const int resolution = 8;

// --- Paramètres du capteur DHT22 ---
const int DHTPIN = 6;
#define DHTTYPE DHT22
DHT dht(DHTPIN, DHTTYPE);
float hygro = 0;
float temp = 0;

// --- Variables pour la lecture DHT ---
unsigned long lastDHTReadTime = 0;
const unsigned long dhtReadInterval = 5000;

// --- Variables pour l'envoi COM (Non-bloquant) ---
unsigned long lastCOMSendTime = 0;
const unsigned long comSendInterval = 1000; // Envoi des données toutes les 1000ms (1 seconde)

// --- Paramètres COM Serie ---
const int RXD2 = 20;
const int TXD2 = 21;

int vitesse = 0;
int new_vitesse = 0;
float rpm = 0;

// SGP30
const int I2C_SDA_PIN = 8;
const int I2C_SCL_PIN = 10;
uint16_t tvoc = 0;
uint16_t co2 = 0;
Adafruit_SGP30 sgp;

// --- INTERRUPTION (Optimisée avec Anti-Rebond) ---
void IRAM_ATTR detectPulse() {
  unsigned long currentTime = micros();
  unsigned long interval = currentTime - lastPulseTime;

  // FILTRE ANTI-REBOND : 4ms min entre deux impulsions
  if (interval > 4000) {
    if (lastPulseTime != 0) {
      pulseInterval = interval;
      newPulseDetected = true;
    }
    lastPulseTime = currentTime;
  }
}

void setup() {
  // Serial 9600 bauds (Attention : 9600 est lent, assure-toi que le Mega est synchro)
  Serial.begin(9600, SERIAL_8N1, RXD2, TXD2);
  Serial.println("Démarrage du contrôle du ventilateur PWM...");

  if (!ledcAttachChannel(fanPWMPin, freq, resolution, ledChannel)) {
    Serial.println("Erreur: Impossible d'attacher le pin au canal LEDC.");
    while(1);
  }

  pinMode(relaiFan, OUTPUT);
  digitalWrite(relaiFan, LOW);

  pinMode(fanTachPin, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(fanTachPin), detectPulse, FALLING);

  Serial.println("LED Channel configuré et attaché au pin.");
  ledcWriteChannel(ledChannel, vitesse);

  dht.begin();
  Serial.println("DHT init");

  Wire.setPins(I2C_SDA_PIN, I2C_SCL_PIN);
  Wire.begin();
  if (!sgp.begin()) {
    Serial.println("Erreur SGP30 non trouvé");
    while (1);
  }
  Serial.println("Capteur SGP30 initialisé.");
}

void loop() {
  // --- Gestion des commandes Série ---
  // Serial.parseInt() est bloquant par défaut (attente du timeout),
  // mais c'est moins grave que les delays précédents.
  if (Serial.available()) {
    new_vitesse = Serial.parseInt();

    // Logique de traitement de la vitesse
    if (new_vitesse > 0 ) {
      if (vitesse == 0) digitalWrite(relaiFan, HIGH);
      vitesse = new_vitesse;
    } else {
      if (new_vitesse == -1) {
        digitalWrite(relaiFan, HIGH);
        autoVitesse();
      } else if (new_vitesse == -2) {
        vitesse = 0;
        digitalWrite(relaiFan, LOW);
      }
    }
    ledcWriteChannel(ledChannel, vitesse);
  }

  // --- Lecture et calcul du RPM ---
  unsigned long localInterval = 0;
  bool localNewPulse = false;

  portENTER_CRITICAL(&mux);
  if (newPulseDetected) {
    localInterval = pulseInterval;
    newPulseDetected = false;
    localNewPulse = true;
  }
  portEXIT_CRITICAL(&mux);

  if (localNewPulse && localInterval > 0) {
    rpm = (60000000.0 / localInterval) / pulsesPerRevolution;
  }

  // --- Gestion de l'arrêt (Timeout RPM) ---
  unsigned long lastTimeSafe;
  portENTER_CRITICAL(&mux);
  lastTimeSafe = lastPulseTime;
  portEXIT_CRITICAL(&mux);

  if (micros() - lastTimeSafe > 2000000) {
      rpm = 0;
  } else if (vitesse == 0 && (micros() - lastTimeSafe > 1000000)) {
     rpm = 0;
  }

  // --- Tâches périodiques ---
  readDHT22();
  readTVOC();
  sendCOM(); // Cette fonction est maintenant non-bloquante
}

// --- Fonction utilitaire pour l'humidité absolue ---
uint32_t getAbsoluteHumidity(float temperature, float relative_humidity) {
  const float rh_fraction = relative_humidity / 100.0f;
  const float svp = 6.112f * exp((17.62f * temperature) / (243.12f + temperature));
  const float vapor_density_gm3 = rh_fraction * svp * (18.015f / 8.314472f) / (273.15f + temperature);
  return (uint32_t)(vapor_density_gm3 * 1000.0f);
}

void readTVOC() {
  if (!sgp.IAQmeasure()) {
    return;
  } else {
    tvoc = sgp.TVOC;
    co2 = sgp.eCO2;
  }

  if (!isnan(temp) && !isnan(hygro)) {
    uint32_t absolute_humidity = getAbsoluteHumidity(temp, hygro);
    sgp.setHumidity(absolute_humidity);
  }
}

// --- Envoi Série Non-Bloquant ---
void sendCOM() {
  // On vérifie si le temps écoulé (1000ms) est passé
  if (millis() - lastCOMSendTime >= comSendInterval) {
    lastCOMSendTime = millis();

    // On envoie tout d'un coup. Le buffer Série de l'ESP32 gère ça très vite.
    // Plus aucun delay() ici !
    Serial.print("RPM:"); Serial.println(rpm);
    Serial.print("temp:"); Serial.println(temp);
    Serial.print("hygro:"); Serial.println(hygro);
    Serial.print("tvoc:"); Serial.println(tvoc);
    Serial.print("co2:"); Serial.println(co2);
  }
}

void readDHT22() {
  if (millis() - lastDHTReadTime >= dhtReadInterval) {
    lastDHTReadTime = millis();
    float h = dht.readHumidity();
    float t = dht.readTemperature();

    if (!isnan(h) && !isnan(t)) {
      hygro = h;
      temp = t;
    }
  }
}

void autoVitesse() {
  if (co2 > 800 || tvoc > 150) {
    vitesse += 20;
  } else if (co2 < 500 || tvoc < 50) {
    vitesse -= 20;
  } else {
    vitesse = 150;
  }
  if (vitesse > 255) vitesse = 255;
  if (vitesse < 10) vitesse = 10;
}

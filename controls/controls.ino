// HERO / Uno R3 (16 MHz ATmega328P). One L298N per side.
// Remove both EN jumper caps on each board. Disconnect motor power at reset/upload.
// D13 is left ENA, so IR feedback must never blink the onboard LED.
#define NO_LED_FEEDBACK_CODE
#include <IRremote.hpp>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <avr/interrupt.h>
#include <util/atomic.h>

#if !defined(__AVR_ATmega328P__) || F_CPU != 16000000UL
#error "Select Arduino Uno (16 MHz ATmega328P) for the HERO pin and timer layout."
#endif
#if defined(IR_USE_AVR_TIMER1)
#error "Leave Timer1 for motor PWM. Use the Uno default Timer2 for IRremote."
#endif

// Right D2..D7 = ENA, IN1, IN2, IN3, IN4, ENB.
// Left D8..D13 = ENB, IN4, IN3, IN2, IN1, ENA.
const uint8_t RIGHT_ENA = 2, RIGHT_ENB = 7;
const uint8_t LEFT_ENA = 13, LEFT_ENB = 8;
const uint8_t ENABLES[] = {RIGHT_ENA, RIGHT_ENB, LEFT_ENA, LEFT_ENB};

struct Motor {
  uint8_t first, second;  // IN1/IN2 on A, IN3/IN4 on B
  bool forwardOnFirst;    // Flip only this flag if a wheel runs backwards.
};

// Keep the original sketch's polarity for each wheel. Check with wheels raised.
const Motor LEFT_A  = {12, 11, false};  // front left
const Motor LEFT_B  = {10,  9, true};   // rear left
const Motor RIGHT_A = { 3,  4, false};  // rear right
const Motor RIGHT_B = { 5,  6, false};  // front right
const Motor MOTORS[] = {LEFT_A, LEFT_B, RIGHT_A, RIGHT_B};

const int IR_PIN = A0; // KY-022 signal pin

// IR command codes (NEC protocol, command byte)
const uint8_t IR_FWD   = 0x18;
const uint8_t IR_REV   = 0x52;
const uint8_t IR_LEFT  = 0x08;
const uint8_t IR_RIGHT = 0x5A;
const uint8_t IR_STOP  = 0x1C;

// --- Tuning ---
// BRAKE_MS:  hold active brake this long before switching direction.
//            Increase if the droid lurches on reversal; decrease if it hesitates.
// RAMP_STEP / RAMP_MS: PWM units changed every RAMP_MS ms.
//            Lower RAMP_STEP or higher RAMP_MS = smoother but slower transitions.
// DEFAULT_SPEED: starting speed on first move command (motors need ~100+ to overcome friction).
const unsigned long BRAKE_MS      = 80;
const int           RAMP_STEP     = 8;
const unsigned long RAMP_MS       = 15;
const int           DEFAULT_SPEED = 150;

enum DriveState {
  STATE_STOPPED,
  STATE_FWD,
  STATE_REV,
  STATE_LEFT,
  STATE_RIGHT,
  STATE_BRAKING_TO_FWD,
  STATE_BRAKING_TO_REV,
  STATE_BRAKING_TO_LEFT,
  STATE_BRAKING_TO_RIGHT,
  STATE_BRAKING_TO_STOP
};

DriveState driveState = STATE_STOPPED;
int currentSpeed = 0;
int targetSpeed  = DEFAULT_SPEED;
unsigned long brakeStartMs = 0;
unsigned long lastRampMs   = 0;

void handleIR();
void handleSerial();
void updateDrive();
void commandFWD();
void commandREV();
void commandLeft();
void commandRight();
void commandSTOP();
void commandSpeed(int s);
void setMotor(const Motor &motor, bool forward);
void activate(DriveState next, bool leftForward, bool rightForward);
void activateFWD();
void activateREV();
void activateLeft();
void activateRight();
void startBraking(DriveState next);
void applyBrake();
void allLow();
void applySpeed();

// ---- Shared software PWM on the four enable pins ----
// Timer1 CTC at 2 MHz. Compare A starts each 4 ms period. Compare B ends
// the pulse. The pins change in two masked writes, leaving serial and INs alone.
// Timer0 remains available for millis() and Timer2 for the IR receiver.
const uint16_t PERIOD_TICKS = 8000;
const uint8_t RIGHT_MASK = _BV(PD2) | _BV(PD7);
const uint8_t LEFT_MASK  = _BV(PB5) | _BV(PB0);
static_assert(RIGHT_ENA == 2 && RIGHT_ENB == 7 && LEFT_ENA == 13 && LEFT_ENB == 8,
              "Update port masks if changing enable pins");
volatile uint16_t highTicks = 0;

// Called only from an ISR or with interrupts masked.
void disableBridges() {
  PORTD &= ~RIGHT_MASK;
  PORTB &= ~LEFT_MASK;
}

ISR(TIMER1_COMPA_vect) {
  const uint16_t ticks = highTicks;
  TIMSK1 = _BV(OCIE1A);
  if (ticks == 0) {
    disableBridges();
    return;
  }
  if (ticks < PERIOD_TICKS) {
    OCR1B = ticks - 1;
    TIFR1 = _BV(OCF1B);  // Discard a stale compare flag.
    // Skip a missed pulse rather than holding a tiny duty high all period.
    if (TCNT1 >= OCR1B) {
      disableBridges();
      return;
    }
    TIMSK1 |= _BV(OCIE1B);
  }
  PORTD |= RIGHT_MASK;
  PORTB |= LEFT_MASK;
}

ISR(TIMER1_COMPB_vect) {
  disableBridges();
}

void beginMotorPwm() {
  ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
    TCCR1B = 0;
    TCCR1A = 0;
    TCNT1 = 0;
    OCR1A = PERIOD_TICKS - 1;
    highTicks = 0;
    disableBridges();
    TIFR1 = _BV(OCF1A) | _BV(OCF1B);
    TIMSK1 = _BV(OCIE1A);
    TCCR1B = _BV(WGM12) | _BV(CS11);  // CTC, clock / 8
  }
}

void applySpeed() {
  const uint16_t ticks = (uint32_t(currentSpeed) * PERIOD_TICKS + 127) / 255;
  ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
    highTicks = ticks;
    if (ticks == 0) {
      TIMSK1 = _BV(OCIE1A);
      disableBridges();  // Disable immediately before any direction change.
    }
  }
}

void setup() {
  for (uint8_t pin : ENABLES) {
    digitalWrite(pin, LOW);
    pinMode(pin, OUTPUT);
  }
  for (const Motor &motor : MOTORS) {
    pinMode(motor.first, OUTPUT);
    pinMode(motor.second, OUTPUT);
  }
  allLow();
  beginMotorPwm();
  Serial.begin(9600);
  IrReceiver.begin(IR_PIN);

  Serial.println(F("Ready. Send FWD | REV | LEFT | RIGHT | STOP | SPEED <0-255> with CR or LF."));
}

void loop() {
  handleIR();
  handleSerial();
  updateDrive();
}

// ---- IR input ----

void handleIR() {
  if (!IrReceiver.decode()) return;

  // Ignore repeat signals — speed control via IR to be added later
  if (!(IrReceiver.decodedIRData.flags & IRDATA_FLAGS_IS_REPEAT)) {
    switch (IrReceiver.decodedIRData.command) {
      case IR_FWD:   commandFWD();   break;
      case IR_REV:   commandREV();   break;
      case IR_LEFT:  commandLeft();  break;
      case IR_RIGHT: commandRight(); break;
      case IR_STOP:  commandSTOP();  break;
      default: break;
    }
  }

  IrReceiver.resume();
}

// ---- Serial input ----

// A partial serial line must not delay IR STOP or the brake ramp.
void handleSerial() {
  static char cmd[24];
  static uint8_t length = 0;
  static bool overflow = false;

  if (!Serial.available()) return;
  const int ch = Serial.read();
  if (ch < 0) return;
  if (ch != '\n' && ch != '\r') {
    if (length == 0 && isspace(ch)) return;
    if (length < sizeof(cmd) - 1 && ch != 0) cmd[length++] = toupper(ch);
    else overflow = true;
    return;
  }

  while (length && cmd[length - 1] == ' ') --length;
  cmd[length] = '\0';
  length = 0;
  if (overflow) {
    overflow = false;
    Serial.println(F("Invalid command"));
    return;
  }
  if (!cmd[0]) return;

  if      (!strcmp(cmd, "FWD"))   commandFWD();
  else if (!strcmp(cmd, "REV"))   commandREV();
  else if (!strcmp(cmd, "LEFT"))  commandLeft();
  else if (!strcmp(cmd, "RIGHT")) commandRight();
  else if (!strcmp(cmd, "STOP"))  commandSTOP();
  else if (!strncmp(cmd, "SPEED ", 6)) {
    char *end;
    const long speed = strtol(cmd + 6, &end, 10);
    if (end != cmd + 6 && !*end && speed >= 0 && speed <= 255) commandSpeed(speed);
    else Serial.println(F("Use SPEED 0-255"));
  } else Serial.println(F("Unknown. Use FWD | REV | LEFT | RIGHT | STOP | SPEED <0-255>"));
}

// ---- Command handlers ----

// Returns true if driveState is a mid-brake transition
bool isBraking() {
  return driveState == STATE_BRAKING_TO_FWD  || driveState == STATE_BRAKING_TO_REV  ||
         driveState == STATE_BRAKING_TO_LEFT || driveState == STATE_BRAKING_TO_RIGHT ||
         driveState == STATE_BRAKING_TO_STOP;
}

void commandFWD() {
  if (driveState == STATE_FWD)     { Serial.println(F("Already FWD")); return; }
  if (driveState == STATE_STOPPED) { activateFWD(); }
  else if (isBraking())            { driveState = STATE_BRAKING_TO_FWD; }
  else                             { startBraking(STATE_BRAKING_TO_FWD); }
  Serial.println(F("CMD: FWD"));
}

void commandREV() {
  if (driveState == STATE_REV)     { Serial.println(F("Already REV")); return; }
  if (driveState == STATE_STOPPED) { activateREV(); }
  else if (isBraking())            { driveState = STATE_BRAKING_TO_REV; }
  else                             { startBraking(STATE_BRAKING_TO_REV); }
  Serial.println(F("CMD: REV"));
}

void commandLeft() {
  if (driveState == STATE_LEFT)    { Serial.println(F("Already LEFT")); return; }
  if (driveState == STATE_STOPPED) { activateLeft(); }
  else if (isBraking())            { driveState = STATE_BRAKING_TO_LEFT; }
  else                             { startBraking(STATE_BRAKING_TO_LEFT); }
  Serial.println(F("CMD: LEFT"));
}

void commandRight() {
  if (driveState == STATE_RIGHT)   { Serial.println(F("Already RIGHT")); return; }
  if (driveState == STATE_STOPPED) { activateRight(); }
  else if (isBraking())            { driveState = STATE_BRAKING_TO_RIGHT; }
  else                             { startBraking(STATE_BRAKING_TO_RIGHT); }
  Serial.println(F("CMD: RIGHT"));
}

void commandSTOP() {
  if (driveState == STATE_STOPPED) { Serial.println(F("Already stopped")); return; }
  if (isBraking())                 { driveState = STATE_BRAKING_TO_STOP; }
  else                             { startBraking(STATE_BRAKING_TO_STOP); }
  Serial.println(F("CMD: STOP"));
}

void commandSpeed(int s) {
  // Motors may not respond below ~100 PWM due to gear friction
  targetSpeed = constrain(s, 0, 255);
  Serial.print(F("Target speed: ")); Serial.println(targetSpeed);
}

// ---- State machine ----

void updateDrive() {
  unsigned long now = millis();

  switch (driveState) {

    case STATE_FWD:
    case STATE_REV:
    case STATE_LEFT:
    case STATE_RIGHT:
      if (now - lastRampMs >= RAMP_MS) {
        lastRampMs = now;
        if      (currentSpeed < targetSpeed) currentSpeed = min(currentSpeed + RAMP_STEP, targetSpeed);
        else if (currentSpeed > targetSpeed) currentSpeed = max(currentSpeed - RAMP_STEP, targetSpeed);
        applySpeed();
      }
      break;

    case STATE_BRAKING_TO_FWD:
    case STATE_BRAKING_TO_REV:
    case STATE_BRAKING_TO_LEFT:
    case STATE_BRAKING_TO_RIGHT:
    case STATE_BRAKING_TO_STOP:
      if (now - lastRampMs >= RAMP_MS && currentSpeed > 0) {
        lastRampMs = now;
        currentSpeed = max(currentSpeed - RAMP_STEP, 0);
        applySpeed();
      }
      if (now - brakeStartMs >= BRAKE_MS && currentSpeed == 0) {
        if      (driveState == STATE_BRAKING_TO_FWD)   activateFWD();
        else if (driveState == STATE_BRAKING_TO_REV)   activateREV();
        else if (driveState == STATE_BRAKING_TO_LEFT)  activateLeft();
        else if (driveState == STATE_BRAKING_TO_RIGHT) activateRight();
        else { allLow(); driveState = STATE_STOPPED; Serial.println(F("Stopped.")); }
      }
      break;

    case STATE_STOPPED:
      break;
  }
}

// ---- Drive helpers ----

void startBraking(DriveState next) {
  driveState   = next;
  brakeStartMs = millis();
  lastRampMs   = millis();
  applyBrake();
}

void setMotor(const Motor &motor, bool forward) {
  const bool firstHigh = (forward == motor.forwardOnFirst);
  digitalWrite(motor.first, firstHigh ? HIGH : LOW);
  digitalWrite(motor.second, firstHigh ? LOW : HIGH);
}

// The state machine reaches this point only with all four enables low.
void activate(DriveState next, bool leftForward, bool rightForward) {
  setMotor(LEFT_A, leftForward);
  setMotor(LEFT_B, leftForward);
  setMotor(RIGHT_A, rightForward);
  setMotor(RIGHT_B, rightForward);
  driveState = next;
  lastRampMs = millis();
}

void activateFWD() {
  activate(STATE_FWD, true, true);
  Serial.println(F("Running FWD."));
}

void activateREV() {
  activate(STATE_REV, false, false);
  Serial.println(F("Running REV."));
}

void activateLeft() {
  activate(STATE_LEFT, false, true);
  Serial.println(F("Running LEFT."));
}

void activateRight() {
  activate(STATE_RIGHT, true, false);
  Serial.println(F("Running RIGHT."));
}

// Equal HIGH inputs brake each enabled bridge while the duty ramps down.
void applyBrake() {
  for (const Motor &motor : MOTORS) {
    digitalWrite(motor.first, HIGH);
    digitalWrite(motor.second, HIGH);
  }
}

void allLow() {
  for (const Motor &motor : MOTORS) {
    digitalWrite(motor.first, LOW);
    digitalWrite(motor.second, LOW);
  }
}

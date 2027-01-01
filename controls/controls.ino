
#include <IRremote.hpp>

// ==================================================
// MOTOR CONFIGURATION
// ==================================================

struct Motor {
  uint8_t en;
  uint8_t in1;
  uint8_t in2;
  bool inverted;

  int current;
  int target;
};

// Format:
// EN, IN1, IN2, inverted, current, target

// PORT (LEFT) L298N
Motor FL = {2, 3, 4, true, 0, 0};
Motor RL = {7, 5, 6, true, 0, 0};

// STARBOARD (RIGHT) L298N
Motor FR = {13, 12, 11, false, 0, 0};
Motor RR = {8, 10, 9, true, 0, 0};

Motor* motors[] = {&FL, &RL, &FR, &RR};

const int MOTOR_COUNT = 4;

// ==================================================
// IR REMOTE CONFIGURATION
// ==================================================

const int IR_PIN = A0;

// Corrected movement commands
const uint8_t IR_FWD   = 0x5A;
const uint8_t IR_REV   = 0x08;
const uint8_t IR_LEFT  = 0x52;
const uint8_t IR_RIGHT = 0x18;
const uint8_t IR_STOP  = 0x1C;

// Dedicated Up / Down speed buttons
const uint8_t IR_SPEED_UP   = 0x09;
const uint8_t IR_SPEED_DOWN = 0x07;

// ==================================================
// TUNING
// ==================================================

const int DEFAULT_SPEED = 180;
const int SPEED_STEP = 15;

const int MIN_SPEED = 0;
const int MAX_SPEED = 255;

// Software PWM: 500 Hz
const unsigned long PWM_PERIOD_US = 2000;

// Acceleration and deceleration
const unsigned long RAMP_MS = 10;
const int RAMP_STEP = 10;

// ==================================================
// GLOBAL STATE
// ==================================================

int driveSpeed = DEFAULT_SPEED;

int leftDirection = 0;
int rightDirection = 0;

unsigned long lastRampMs = 0;
unsigned long pwmStartUs = 0;

char serialBuffer[32];
uint8_t serialIndex = 0;
bool serialOverflow = false;

// ==================================================
// MOTOR INITIALIZATION
// ==================================================

void initMotor(Motor &m) {
  pinMode(m.en, OUTPUT);
  digitalWrite(m.en, LOW);

  pinMode(m.in1, OUTPUT);
  pinMode(m.in2, OUTPUT);

  digitalWrite(m.in1, LOW);
  digitalWrite(m.in2, LOW);
}

// ==================================================
// MOTOR DIRECTION
// ==================================================

int signOf(int value) {
  return (value > 0) - (value < 0);
}

void setMotorDirection(Motor &m, int direction) {

  // Disable output before changing direction.
  digitalWrite(m.en, LOW);

  if (m.inverted) {
    direction = -direction;
  }

  if (direction > 0) {
    digitalWrite(m.in1, HIGH);
    digitalWrite(m.in2, LOW);
  }
  else if (direction < 0) {
    digitalWrite(m.in1, LOW);
    digitalWrite(m.in2, HIGH);
  }
  else {
    digitalWrite(m.in1, LOW);
    digitalWrite(m.in2, LOW);
  }
}

// ==================================================
// SOFTWARE PWM
// ==================================================

void updatePWM() {
  unsigned long now = micros();
  unsigned long elapsed = now - pwmStartUs;

  if (elapsed >= PWM_PERIOD_US) {
    pwmStartUs +=
      (elapsed / PWM_PERIOD_US) * PWM_PERIOD_US;

    elapsed = now - pwmStartUs;
  }

  for (int i = 0; i < MOTOR_COUNT; i++) {
    Motor &m = *motors[i];

    int duty = abs(m.current);

    if (duty == 0) {
      digitalWrite(m.en, LOW);
    }
    else if (duty >= 255) {
      digitalWrite(m.en, HIGH);
    }
    else {
      unsigned long onTime =
        (unsigned long)duty * PWM_PERIOD_US / 255;

      digitalWrite(
        m.en,
        elapsed < onTime ? HIGH : LOW
      );
    }
  }
}

// ==================================================
// ACCELERATION / DECELERATION
// ==================================================

void updateRamp() {
  unsigned long now = millis();

  if (now - lastRampMs < RAMP_MS) {
    return;
  }

  lastRampMs = now;

  for (int i = 0; i < MOTOR_COUNT; i++) {
    Motor &m = *motors[i];

    int previous = m.current;
    int desired = m.target;

    // Decelerate to zero before reversing.
    if (m.current != 0 &&
        signOf(m.current) != signOf(desired)) {
      desired = 0;
    }

    if (m.current < desired) {
      m.current = min(
        m.current + RAMP_STEP,
        desired
      );
    }
    else if (m.current > desired) {
      m.current = max(
        m.current - RAMP_STEP,
        desired
      );
    }

    // Update physical motor direction only
    // when its signed speed changes direction.
    if (signOf(previous) != signOf(m.current)) {
      setMotorDirection(m, signOf(m.current));
    }
  }
}

// ==================================================
// DIFFERENTIAL DRIVE
// ==================================================

void updateTargets() {
  FL.target = leftDirection * driveSpeed;
  RL.target = leftDirection * driveSpeed;

  FR.target = rightDirection * driveSpeed;
  RR.target = rightDirection * driveSpeed;
}

void drive(int left, int right) {
  leftDirection = left;
  rightDirection = right;

  updateTargets();
}

void forward() {
  drive(1, 1);
  Serial.println("CMD: FORWARD");
}

void reverse() {
  drive(-1, -1);
  Serial.println("CMD: REVERSE");
}

void turnLeft() {
  drive(-1, 1);
  Serial.println("CMD: LEFT");
}

void turnRight() {
  drive(1, -1);
  Serial.println("CMD: RIGHT");
}

void stopDrive() {
  leftDirection = 0;
  rightDirection = 0;

  // Immediately disable all motor outputs.
  for (int i = 0; i < MOTOR_COUNT; i++) {
    Motor &m = *motors[i];

    m.current = 0;
    m.target = 0;

    setMotorDirection(m, 0);
  }

  Serial.println("CMD: STOP");
}

// ==================================================
// SPEED CONTROL
// ==================================================

void setSpeed(int speed) {
  driveSpeed = constrain(
    speed,
    MIN_SPEED,
    MAX_SPEED
  );

  // Preserve the current movement direction.
  updateTargets();

  Serial.print("SPEED: ");
  Serial.print(driveSpeed);
  Serial.print(" / 255 (");
  Serial.print(driveSpeed * 100L / 255);
  Serial.println("%)");
}

void increaseSpeed() {
  setSpeed(driveSpeed + SPEED_STEP);
}

void decreaseSpeed() {
  setSpeed(driveSpeed - SPEED_STEP);
}

// ==================================================
// IR INPUT
// ==================================================

void handleIR() {
  if (!IrReceiver.decode()) {
    return;
  }

  uint16_t command =
    IrReceiver.decodedIRData.command;

  bool repeat =
    IrReceiver.decodedIRData.flags &
    IRDATA_FLAGS_IS_REPEAT;

  bool valid =
    IrReceiver.decodedIRData.protocol == NEC;

  IrReceiver.resume();

  // One action per physical button press.
  if (repeat || !valid) {
    return;
  }

  Serial.print("IR command: 0x");
  Serial.println(command, HEX);

  switch (command) {

    // ------------------------------
    // Movement
    // ------------------------------

    case IR_FWD:
      forward();
      break;

    case IR_REV:
      reverse();
      break;

    case IR_LEFT:
      turnLeft();
      break;

    case IR_RIGHT:
      turnRight();
      break;

    case IR_STOP:
      stopDrive();
      break;

    // ------------------------------
    // Speed adjustment
    // ------------------------------

    case IR_SPEED_UP:
      increaseSpeed();
      break;

    case IR_SPEED_DOWN:
      decreaseSpeed();
      break;

    default:
      Serial.println("Unassigned IR command");
      break;
  }
}

// ==================================================
// SERIAL INPUT
// ==================================================

void executeSerial(char* cmd) {

  if (strcmp(cmd, "FWD") == 0) {
    forward();
  }
  else if (strcmp(cmd, "REV") == 0 ||
           strcmp(cmd, "BACK") == 0) {
    reverse();
  }
  else if (strcmp(cmd, "LEFT") == 0) {
    turnLeft();
  }
  else if (strcmp(cmd, "RIGHT") == 0) {
    turnRight();
  }
  else if (strcmp(cmd, "STOP") == 0) {
    stopDrive();
  }
  else if (strcmp(cmd, "UP") == 0) {
    increaseSpeed();
  }
  else if (strcmp(cmd, "DOWN") == 0) {
    decreaseSpeed();
  }
  else if (strncmp(cmd, "SPEED ", 6) == 0) {
    setSpeed(atoi(cmd + 6));
  }
  else if (strcmp(cmd, "STATUS") == 0) {
    Serial.print("Speed: ");
    Serial.println(driveSpeed);

    Serial.print("Left direction: ");
    Serial.println(leftDirection);

    Serial.print("Right direction: ");
    Serial.println(rightDirection);
  }
  else {
    Serial.println("Unknown command");
  }
}

void handleSerial() {

  // Process one character per loop to
  // minimize disruption to software PWM.
  if (!Serial.available()) {
    return;
  }

  char c = Serial.read();

  if (c == '\r') {
    return;
  }

  if (c == '\n') {

    if (!serialOverflow && serialIndex > 0) {
      serialBuffer[serialIndex] = '\0';
      executeSerial(serialBuffer);
    }

    serialIndex = 0;
    serialOverflow = false;
  }
  else if (!serialOverflow &&
           serialIndex < sizeof(serialBuffer) - 1) {
    serialBuffer[serialIndex++] =
      toupper((unsigned char)c);
  }
  else {
    serialOverflow = true;
  }
}

// ==================================================
// SETUP
// ==================================================

void setup() {

  for (int i = 0; i < MOTOR_COUNT; i++) {
    initMotor(*motors[i]);
  }

  Serial.begin(115200);

  // Disable LED feedback because pin 13
  // controls the starboard motor driver.
  IrReceiver.begin(
    IR_PIN,
    DISABLE_LED_FEEDBACK
  );

  pwmStartUs = micros();
  lastRampMs = millis();

  Serial.println("========================");
  Serial.println("MOUSE DROID CONTROLLER");
  Serial.println("========================");
  Serial.println("Software PWM: 500 Hz");
  Serial.println("IR remote ready.");
  Serial.println();
  Serial.println("REMOTE:");
  Serial.println("2    - Forward");
  Serial.println("4    - Left");
  Serial.println("5    - Stop");
  Serial.println("6    - Right");
  Serial.println("8    - Reverse");
  Serial.println("Up   - Increase speed");
  Serial.println("Down - Decrease speed");
  Serial.println();
  Serial.println("SERIAL:");
  Serial.println("FWD | REV | LEFT | RIGHT");
  Serial.println("STOP | UP | DOWN | STATUS");
  Serial.println("SPEED 0-255");
  Serial.println();

  setSpeed(DEFAULT_SPEED);
}

// ==================================================
// MAIN LOOP
// ==================================================

void loop() {
  updatePWM();

  handleIR();
  handleSerial();

  updateRamp();
  updatePWM();
}

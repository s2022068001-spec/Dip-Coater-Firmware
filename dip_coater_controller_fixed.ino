#include <Wire.h>
#include <LiquidCrystal_I2C.h>

LiquidCrystal_I2C lcd(0x27, 20, 4);

// --- Pin Definitions ---
#define dirPin 12
#define stepPin 11
#define BTN_UP 2
#define BTN_DOWN 3
#define BTN_SELECT 4
#define BTN_START 6

// Manual Control Pins
#define BTN_JOG_UP 5
#define BTN_JOG_DOWN 7

// --- Variables ---
int cycles = 1;
float travelDist = 100.0;
int dwellTime = 10;
int dryTime = 10;
int speedState = 1;
int jogSpeedState = 1;
int cursorIndex = 0;
bool needsUpdate = true;

// --- Motor & Speed Settings ---
float spmm = 400.0;
int speedVal = 1250;
int jogSpeedVal = 800;

// --- Jog state (non‑blocking) ---
unsigned long lastJogStep = 0;
bool jogStepState = LOW;
int  jogDirection = 0;

unsigned long jogUpDebounce = 0, jogDownDebounce = 0;
bool jogUpStable = false, jogDownStable = false;
const unsigned long debounceDelay = 10;

// --- Automatic cycle state machine ---
bool cycleActive = false;
enum CycleState { SUBMERGING, DWELLING, RETRACTING, DRYING, COMPLETE };
CycleState cycleState = SUBMERGING;
bool paused = false;
int currentCycle = 0;
long totalSteps = 0;
long stepsRemaining = 0;
unsigned long dwellStartTime = 0;
unsigned long dryStartTime = 0;

unsigned long cycleLastStepTime = 0;
bool cycleStepState = LOW;

// Debounce for START/SELECT during cycle
bool startPrevStable = false, selectPrevStable = false;
unsigned long startDebounce = 0, selectDebounce = 0;
bool startStable = false, selectStable = false;
const unsigned long cycleDebounce = 20;

bool cycleDisplayUpdate = false;

void setup() {
  pinMode(stepPin, OUTPUT);
  pinMode(dirPin, OUTPUT);
  pinMode(BTN_UP, INPUT_PULLUP);
  pinMode(BTN_DOWN, INPUT_PULLUP);
  pinMode(BTN_SELECT, INPUT_PULLUP);
  pinMode(BTN_START, INPUT_PULLUP);
  pinMode(BTN_JOG_UP, INPUT_PULLUP);
  pinMode(BTN_JOG_DOWN, INPUT_PULLUP);

  lcd.init();
  lcd.backlight();
  lcd.print("System Initialized");
  delay(1000);
  lcd.clear();
}

void loop() {
  // ================== JOG (only when idle) ==================
  if (!cycleActive) {
    bool rawUp   = (digitalRead(BTN_JOG_UP) == LOW);
    bool rawDown = (digitalRead(BTN_JOG_DOWN) == LOW);

    if (rawUp) {
      if (!jogUpStable) {
        if (jogUpDebounce == 0) jogUpDebounce = millis();
        else if (millis() - jogUpDebounce >= debounceDelay) jogUpStable = true;
      }
    } else {
      jogUpStable = false;
      jogUpDebounce = 0;
    }

    if (rawDown) {
      if (!jogDownStable) {
        if (jogDownDebounce == 0) jogDownDebounce = millis();
        else if (millis() - jogDownDebounce >= debounceDelay) jogDownStable = true;
      }
    } else {
      jogDownStable = false;
      jogDownDebounce = 0;
    }

    int newJogDir = 0;
    if (jogUpStable) newJogDir = 1;
    else if (jogDownStable) newJogDir = 2;

    if (newJogDir != jogDirection) {
      jogDirection = newJogDir;
      if (jogDirection != 0) {
        lcd.setCursor(0, 3);
        if (jogDirection == 1) lcd.print("Moving UP...        ");
        else                   lcd.print("Moving DOWN...      ");
        digitalWrite(dirPin, (jogDirection == 1) ? LOW : HIGH);
      } else {
        needsUpdate = true;
      }
    }

    if (jogDirection != 0) {
      unsigned long now = micros();
      unsigned long stepInterval = jogSpeedVal;
      if (now - lastJogStep >= stepInterval) {
        jogStepState = !jogStepState;
        digitalWrite(stepPin, jogStepState);
        lastJogStep = now;
      }
    } else {
      digitalWrite(stepPin, LOW);
      jogStepState = LOW;
    }
  }

  // ================== CYCLE STATE MACHINE ==================
  if (cycleActive) {
    bool rawStart  = (digitalRead(BTN_START) == LOW);
    bool rawSelect = (digitalRead(BTN_SELECT) == LOW);

    if (rawStart) {
      if (!startStable) {
        if (startDebounce == 0) startDebounce = millis();
        else if (millis() - startDebounce >= cycleDebounce) startStable = true;
      }
    } else {
      startStable = false;
      startDebounce = 0;
    }

    if (rawSelect) {
      if (!selectStable) {
        if (selectDebounce == 0) selectDebounce = millis();
        else if (millis() - selectDebounce >= cycleDebounce) selectStable = true;
      }
    } else {
      selectStable = false;
      selectDebounce = 0;
    }

    if (startStable && !startPrevStable) {
      paused = !paused;
      cycleDisplayUpdate = true;
    }

    if (selectStable && !selectPrevStable && paused) {
      abortCycle();
    }

    startPrevStable = startStable;
    selectPrevStable = selectStable;

    if (!paused) {
      switch (cycleState) {
        case SUBMERGING:
          digitalWrite(dirPin, HIGH);
          if (stepsRemaining > 0) {
            if (micros() - cycleLastStepTime >= speedVal) {
              cycleStepState = !cycleStepState;
              digitalWrite(stepPin, cycleStepState);
              cycleLastStepTime = micros();
              if (!cycleStepState) stepsRemaining--;
            }
          } else {
            dwellStartTime = millis();
            cycleState = DWELLING;
            cycleDisplayUpdate = true;
          }
          break;

        case DWELLING:
          if (millis() - dwellStartTime >= (unsigned long)(dwellTime * 1000UL)) {
            stepsRemaining = totalSteps;
            cycleState = RETRACTING;
            cycleDisplayUpdate = true;
          }
          break;

        case RETRACTING:
          digitalWrite(dirPin, LOW);
          if (stepsRemaining > 0) {
            if (micros() - cycleLastStepTime >= speedVal) {
              cycleStepState = !cycleStepState;
              digitalWrite(stepPin, cycleStepState);
              cycleLastStepTime = micros();
              if (!cycleStepState) stepsRemaining--;
            }
          } else {
            if (dryTime > 0) {
              dryStartTime = millis();
              cycleState = DRYING;
              cycleDisplayUpdate = true;
            } else {
              advanceOrComplete();
            }
          }
          break;

        case DRYING:
          if (millis() - dryStartTime >= (unsigned long)(dryTime * 1000UL)) {
            advanceOrComplete();
          }
          break;

        case COMPLETE:
          break;
      }
    }

    if (cycleDisplayUpdate) {
      lcd.clear();
      lcd.setCursor(0, 0);
      lcd.print("Cycle "); lcd.print(currentCycle); lcd.print("/"); lcd.print(cycles);
      lcd.setCursor(0, 1);
      if (paused) lcd.print("** PAUSED **      ");
      else {
        switch (cycleState) {
          case SUBMERGING: lcd.print("Submerging...     "); break;
          case DWELLING:   lcd.print("Dwelling...       "); break;
          case RETRACTING: lcd.print("Retracting...     "); break;
          case DRYING:     lcd.print("Drying...         "); break;
          case COMPLETE:   lcd.print("Cycle Complete!   "); break;
        }
      }
      if (paused) {
        lcd.setCursor(0, 2);
        lcd.print("START=resume SEL=stop");
      }
      cycleDisplayUpdate = false;
    }

    if (cycleState == COMPLETE) {
      delay(3000);
      abortCycle();
    }
    return;
  }

  // ================== MENU (idle) ==================
  if (needsUpdate) {
    updateDisplay();
    needsUpdate = false;
  }

  if (jogDirection == 0) {
    if (checkButton(BTN_SELECT, false)) {
      cursorIndex = (cursorIndex + 1) % 6;
      needsUpdate = true;
    }
    if (checkButton(BTN_UP, true)) {
      adjustValue(1);
      needsUpdate = true;
    }
    if (checkButton(BTN_DOWN, true)) {
      adjustValue(-1);
      needsUpdate = true;
    }
    if (checkButton(BTN_START, false)) {
      startCycle();
    }
  }
}

void startCycle() {
  currentCycle = 1;
  totalSteps = (long)(spmm * travelDist);
  stepsRemaining = totalSteps;
  cycleState = SUBMERGING;
  paused = false;
  cycleActive = true;
  cycleDisplayUpdate = true;
  cycleLastStepTime = micros();
  cycleStepState = LOW;
  digitalWrite(stepPin, LOW);
}

void abortCycle() {
  cycleActive = false;
  paused = false;
  digitalWrite(stepPin, LOW);
  lcd.clear();
  needsUpdate = true;
}

// Decides, at the end of RETRACTING (no dry step) or DRYING, whether the run
// is finished or should move on to the next cycle. currentCycle is checked
// against cycles BEFORE incrementing, so it can never overshoot cycles and
// the "Cycle X/Y" display is always correct, including at COMPLETE.
void advanceOrComplete() {
  if (currentCycle >= cycles) {
    cycleState = COMPLETE;
  } else {
    currentCycle++;
    stepsRemaining = totalSteps;
    cycleState = SUBMERGING;
  }
  cycleDisplayUpdate = true;
}

bool checkButton(int pin, bool allowRepeat) {
  if (digitalRead(pin) == LOW) {
    delay(50);
    if (digitalRead(pin) == LOW) {
      if (!allowRepeat) {
        while(digitalRead(pin) == LOW);
      } else {
        delay(150);
      }
      return true;
    }
  }
  return false;
}

void adjustValue(int dir) {
  switch(cursorIndex) {
    case 0: cycles = constrain(cycles + dir, 1, 99); break;
    case 1: travelDist = constrain(travelDist + dir, 1.0, 500.0); break;
    case 2: dwellTime = constrain(dwellTime + dir, 0, 999); break;
    case 3: dryTime = constrain(dryTime + dir, 0, 999); break;
    case 4:
      speedState = constrain(speedState + dir, 0, 2);
      speedVal = (speedState == 0) ? 2500 : (speedState == 1) ? 1250 : 150;
      break;
    case 5:
      jogSpeedState = constrain(jogSpeedState + dir, 0, 2);
      jogSpeedVal = (jogSpeedState == 0) ? 2000 : (jogSpeedState == 1) ? 800 : 300;
      break;
  }
}

void updateDisplay() {
  lcd.setCursor(0,0); 
  lcd.print(cursorIndex==0 ? ">" : " "); lcd.print("Cyc:"); lcd.print(cycles); lcd.print("   ");
  lcd.setCursor(9,0); 
  lcd.print(cursorIndex==1 ? ">" : " "); lcd.print("Dst:"); lcd.print((int)travelDist); lcd.print("mm   ");

  lcd.setCursor(0,1); 
  lcd.print(cursorIndex==2 ? ">" : " "); lcd.print("Dwl:"); lcd.print(dwellTime); lcd.print("s   ");
  lcd.setCursor(10,1); 
  lcd.print(cursorIndex==3 ? ">" : " "); lcd.print("Dry:"); lcd.print(dryTime); lcd.print("s   ");

  lcd.setCursor(0,2); 
  lcd.print(cursorIndex==4 ? ">" : " "); lcd.print("Spd:");
  if (speedState == 0) lcd.print("LOW ");
  else if (speedState == 1) lcd.print("MED ");
  else lcd.print("HIGH");
  lcd.print(" ");

  lcd.setCursor(9,2);
  lcd.print(cursorIndex==5 ? ">" : " "); lcd.print("Jog:");
  if (jogSpeedState == 0) lcd.print("SLO");
  else if (jogSpeedState == 1) lcd.print("MED");
  else lcd.print("FST");
  lcd.print("   ");

  if (jogDirection == 0) {
    lcd.setCursor(0,3);
    lcd.print("READY - Press START ");
  }
}

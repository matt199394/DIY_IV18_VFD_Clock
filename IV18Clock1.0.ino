// DIY IV18 VFD Real time digital clock by M.Angelini
// User can set the time and the date with a single button:
//   - SHORT push : enters setting mode / moves to the next field
//                  (hours -> minutes -> seconds -> day -> month -> year -> exit)
//   - LONG push  : increments the selected field (hold to auto-repeat)
// While setting, the whole time (or the whole date) stays on the display and
// ONLY the field being edited blinks, so the user always sees the full context.
// The button handling is fully non-blocking (millis based), so the display
// never freezes and the button always responds.
//
// Code taken from https://www.valvewizard.co.uk/iv18clock.html and slightly
// modified to operate with two ULN2803 instead of ILQ615


#include <Wire.h>
#include "RTClib.h"

RTC_DS3231 rtc;


// Definitions

#define BUTTON_PIN        14      // pushbutton pin (this is also analog pin 0, but INTERNAL_PULLUP only works when you refer to this pin as '14')
#define SER_DATA_PIN       5      // serial data pin for VFD-grids shift register
#define SER_LAT_PIN        3      // latch pin for VFD-grids shift register
#define SER_CLK_PIN        2      // clock pin for VFD-grids shift register

#define LONG_PUSH_TIME   700UL    // ms of hold before a long push (first increment)
#define REPEAT_TIME      250UL    // ms between auto-repeat increments while held
#define DEBOUNCE_TIME     30UL    // ms of button debouncing
#define EDIT_TIMEOUT   15000UL    // ms of inactivity before leaving setting mode
#define BLINK_INTERVAL   500UL    // ms half-period of the blinking field
#define DATE_INTERVAL  30000UL    // ms between automatic date displays
#define DATE_HOLD       4000UL    // ms the date stays on the display
//#define SERIAL                  // uncomment for debug


byte sevenSeg[12] = {
  B01111110, //'0'
  B01000100, //'1'
  B11011010, //'2'
  B11010110, //'3'
  B11100100, //'4'
  B10110110, //'5'
  B10111110, //'6'
  B01010100, //'7'
  B11111110, //'8'
  B11110110, //'9'
  B11110000, //degrees symbol
  B00111010, //'C'
};

const byte DASH_SEG = 128;      // only segment G lit: used as '-'


/*******************************************************************************
 * User setting / display state
 ******************************************************************************/
// Fields cycled by short pushes:
// 0 = hours, 1 = minutes, 2 = seconds  (shown on the TIME view)
// 3 = day,   4 = month,   5 = year     (shown on the DATE view)
byte editField = 0;
boolean editActive = false;
boolean blinkOn = true;
unsigned long blinkTimer = 0;
unsigned long lastActionMs = 0;

boolean showingDate = false;        // periodic date display (normal mode)
unsigned long dateShowStartMs = 0;
unsigned long lastDateMs = 0;


/*******************************************************************************
 * Button state (active low, momentary)
 ******************************************************************************/
boolean btnRawPressedLast = false;
boolean btnStablePressed = false;
unsigned long btnRawChangeMs = 0;
unsigned long btnPressStartMs = 0;
boolean btnLongFired = false;
unsigned long btnLastRepeatMs = 0;
boolean btnShortEvent = false;
boolean btnLongEvent = false;


/*******************************************************************************
 * Function prototypes
 ******************************************************************************/
void updateVFD(int pos, byte num, boolean decPoint);
void clearVFD(void);
void renderDisplay(void);
void pollButton(unsigned long now);
void handleEvents(unsigned long now);
void handleTimers(unsigned long now);
void startEdit(unsigned long now);
void nextField(unsigned long now);
void exitEdit(unsigned long now);
void incrementField(byte field);
byte daysInMonth(byte month, unsigned int year);


void setup(){
  #ifdef SERIAL
  Serial.begin(9600);   // Setup Arduino serial connection
  #endif

  pinMode(SER_DATA_PIN,OUTPUT);
  pinMode(SER_CLK_PIN,OUTPUT);
  pinMode(SER_LAT_PIN,OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP); //Button Input pin with internal pull-up
  digitalWrite(SER_CLK_PIN, LOW);
  digitalWrite(SER_LAT_PIN, HIGH);

  if (!rtc.begin()) {
    #ifdef SERIAL
    Serial.println("Controlla le connessioni");
    #endif
    while(true);
  }

  //uncomment to set RTC time
   /*
    if (rtc.lostPower()) {
    #ifdef SERIAL
    Serial.println("Imposto data/ora");
    #endif
    rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
    // rtc.adjust(DateTime(2014, 1, 21, 3, 0, 0));
   }
   */

  lastDateMs = millis();
}


void loop(){
  unsigned long now = millis();

  pollButton(now);
  handleEvents(now);
  handleTimers(now);
  renderDisplay();
}


/*******************************************************************************
 * Shift out one digit: grid bit + segments byte (LSB first, clock idles low).
 * Leftmost digit is position 7, rightmost is position 0.
 * The display is multiplexed: this must be called for every lit digit on
 * every pass of loop().
 ******************************************************************************/
void updateVFD(int pos, byte num, boolean decPoint){
     if(pos >= 0 && pos < 9){               //Only accept valid positons on the display
      digitalWrite(SER_CLK_PIN, LOW);
      digitalWrite(SER_DATA_PIN, LOW);
      digitalWrite(SER_LAT_PIN, LOW);
      num = num + decPoint;                // sets the LSB to turn on the decimal point
      word wordOut = (1 << (pos+8)) + num; // concatenate bytes into a 16-bit word to shift out
      boolean pinState;

        for (byte i=0; i<16; i++){        // once for each bit of data
          digitalWrite(SER_CLK_PIN, LOW);
          if (wordOut & (1<<i)){          // mask the data to see if the bit we want is 1 or 0
            pinState = 0;                 // set to 1 if true
          }
          else{
            pinState = 1;
          }

          digitalWrite(SER_DATA_PIN, pinState); //Send bit to register
          digitalWrite(SER_CLK_PIN, HIGH);      //register shifts bits on rising edge of clock
          digitalWrite(SER_DATA_PIN, LOW);      //reset the data pin to prevent bleed through
        }

        digitalWrite(SER_CLK_PIN, LOW);
        digitalWrite(SER_LAT_PIN, HIGH); //Latch the word to light the VFD
        delayMicroseconds(500); //This delay slows down the multiplexing to get get the brightest display (but too long causes flickering)

      clearVFD();
    }
}

void clearVFD(void){
    digitalWrite(SER_DATA_PIN, HIGH);          //clear data and latch pins
    digitalWrite(SER_LAT_PIN, LOW);
        for (byte i=0; i<16; i++){            //once for each bit of data
            digitalWrite(SER_CLK_PIN, LOW);
            digitalWrite(SER_CLK_PIN, HIGH);  //register shifts bits on rising edge of clock
            }
    digitalWrite(SER_CLK_PIN, LOW);
    digitalWrite(SER_LAT_PIN, HIGH);          //Latch the word to update the VFD
}


/*******************************************************************************
 * Renders one complete frame of the display.
 *   TIME view : HH-MM-SS          (positions 7,6 - 5 - 4,3 - 2 - 1,0)
 *   DATE view : DD.MM.YYYY        (positions 7,6 - 5,4 - 3,2,1,0, dots after day and month)
 * The view is chosen by the current mode; while editing, the whole time/date
 * is shown and only the digits of the field being edited are blanked during
 * the "off" phase of the blink.
 ******************************************************************************/
void renderDisplay(){
  DateTime t = rtc.now();   // Get time from the DS3231

  byte segs[8]     = {0,0,0,0,0,0,0,0};
  boolean lit[8]   = {false,false,false,false,false,false,false,false};
  boolean dp[8]    = {false,false,false,false,false,false,false,false};

  boolean dateView;
  if(editActive){
    dateView = (editField >= 3);    // day, month, year are edited on the date view
  }
  else{
    dateView = showingDate;
  }

  if(dateView){
    byte d = t.day();
    byte m = t.month();
    unsigned int y = t.year();

    segs[7] = sevenSeg[d/10];          lit[7] = true;
    segs[6] = sevenSeg[d%10];          lit[6] = true;  dp[6] = true;   // day.
    segs[5] = sevenSeg[m/10];          lit[5] = true;
    segs[4] = sevenSeg[m%10];          lit[4] = true;  dp[4] = true;   // month.
    segs[3] = sevenSeg[(y/1000)%10];   lit[3] = true;
    segs[2] = sevenSeg[(y/100)%10];    lit[2] = true;
    segs[1] = sevenSeg[(y/10)%10];     lit[1] = true;
    segs[0] = sevenSeg[y%10];          lit[0] = true;
  }
  else{
    byte hh = t.hour();
    byte mm = t.minute();
    byte ss = t.second();

    segs[7] = sevenSeg[hh/10];         lit[7] = true;
    segs[6] = sevenSeg[hh%10];         lit[6] = true;
    segs[5] = DASH_SEG;                lit[5] = true;
    segs[4] = sevenSeg[mm/10];         lit[4] = true;
    segs[3] = sevenSeg[mm%10];         lit[3] = true;
    segs[2] = DASH_SEG;                lit[2] = true;
    segs[1] = sevenSeg[ss/10];         lit[1] = true;
    segs[0] = sevenSeg[ss%10];         lit[0] = true;
  }

  // Blink only the field being edited (blank its digits in the "off" phase)
  if(editActive && !blinkOn){
    byte first = 0, last = 0;   // first = leftmost position, last = rightmost
    switch(editField){
      case 0: first = 7; last = 6; break;   // hours  (7,6)
      case 1: first = 4; last = 3; break;   // minutes(4,3)
      case 2: first = 1; last = 0; break;   // seconds(1,0)
      case 3: first = 7; last = 6; break;   // day    (7,6)
      case 4: first = 5; last = 4; break;   // month  (5,4)
      case 5: first = 3; last = 0; break;   // year   (3,2,1,0)
    }
    for(int p = last; p <= first; p++){
      lit[p] = false;
    }
  }

  for(int p = 7; p >= 0; p--){
    if(lit[p]){
      updateVFD(p, segs[p], dp[p]);
    }
  }
}


/*******************************************************************************
 * Button polling with debouncing, short-push and long-push (with auto-repeat)
 * detection. Generates the one-shot events btnShortEvent / btnLongEvent.
 * A release after a long push does NOT generate a short push, so there is
 * never an accidental mode change while holding the button.
 ******************************************************************************/
void pollButton(unsigned long now){
  boolean raw = (digitalRead(BUTTON_PIN) == LOW);   // active low

  if(raw != btnRawPressedLast){                     // raw state changed: restart debounce
    btnRawPressedLast = raw;
    btnRawChangeMs = now;
  }

  if(now - btnRawChangeMs >= DEBOUNCE_TIME && raw != btnStablePressed){
    btnStablePressed = raw;                         // stable state changed
    if(btnStablePressed){
      btnPressStartMs = now;
      btnLongFired = false;
    }
    else if(!btnLongFired){
      btnShortEvent = true;                         // released before long push
    }
  }

  if(btnStablePressed){
    if(!btnLongFired){
      if(now - btnPressStartMs >= LONG_PUSH_TIME){  // first long push
        btnLongFired = true;
        btnLastRepeatMs = now;
        btnLongEvent = true;
      }
    }
    else if(now - btnLastRepeatMs >= REPEAT_TIME){  // auto-repeat while held
      btnLastRepeatMs = now;
      btnLongEvent = true;
    }
  }
}


/*******************************************************************************
 * Button events: short push enters setting mode / advances the field / exits,
 * long push increments the selected field.
 ******************************************************************************/
void handleEvents(unsigned long now){
  if(btnShortEvent){
    btnShortEvent = false;
    if(!editActive){
      startEdit(now);
    }
    else{
      nextField(now);
    }
  }

  if(btnLongEvent){
    btnLongEvent = false;
    if(editActive){
      incrementField(editField);
      lastActionMs = now;
      blinkOn = true;          // show the new value immediately
      blinkTimer = now;
    }
  }
}


/*******************************************************************************
 * Time based logic: blinking, inactivity timeout, automatic date display.
 ******************************************************************************/
void handleTimers(unsigned long now){
  if(editActive){
    if(now - blinkTimer >= BLINK_INTERVAL){
      blinkTimer = now;
      blinkOn = !blinkOn;
    }
    if(now - lastActionMs >= EDIT_TIMEOUT){   // left alone: go back to the clock
      exitEdit(now);
    }
    showingDate = false;
  }
  else if(showingDate){
    if(now - dateShowStartMs >= DATE_HOLD){
      showingDate = false;
      lastDateMs = now;
    }
  }
  else if(now - lastDateMs >= DATE_INTERVAL){
    showingDate = true;
    dateShowStartMs = now;
  }
}


void startEdit(unsigned long now){
  editActive = true;
  editField = 0;                // always start from hours
  blinkOn = true;
  blinkTimer = now;
  lastActionMs = now;
  showingDate = false;
}


void nextField(unsigned long now){
  editField++;
  blinkOn = true;
  blinkTimer = now;
  lastActionMs = now;
  if(editField > 5){
    exitEdit(now);
  }
}


void exitEdit(unsigned long now){
  editActive = false;
  lastActionMs = now;
  lastDateMs = now;             // restart the date interval from now
  showingDate = false;
  #ifdef SERIAL
  Serial.println("Exit setting mode");
  #endif
}


/*******************************************************************************
 * Increments the selected field and writes the new date/time to the RTC.
 * Other fields keep their current (live) values.
 ******************************************************************************/
void incrementField(byte field){
  DateTime t = rtc.now();

  byte hh = t.hour();
  byte mm = t.minute();
  byte ss = t.second();
  byte dd = t.day();
  byte mo = t.month();
  unsigned int yy = t.year();

  switch(field){
    case 0:                                   // hours: 0..23
      hh++;
      if(hh > 23) hh = 0;
      break;
    case 1:                                   // minutes: 0..59
      mm++;
      if(mm > 59) mm = 0;
      break;
    case 2:                                   // seconds: 0..59
      ss++;
      if(ss > 59) ss = 0;
      break;
    case 3:                                   // day: 1..last day of the month
      dd++;
      if(dd > daysInMonth(mo, yy)) dd = 1;
      break;
    case 4:                                   // month: 1..12
      mo++;
      if(mo > 12) mo = 1;
      if(dd > daysInMonth(mo, yy)) dd = daysInMonth(mo, yy);  // e.g. 31 -> 30/28
      break;
    case 5:                                   // year: 2000..2099
      yy++;
      if(yy > 2099) yy = 2000;
      if(dd > daysInMonth(mo, yy)) dd = daysInMonth(mo, yy);  // 29/02 handling
      break;
  }

  rtc.adjust(DateTime(yy, mo, dd, hh, mm, ss));

  #ifdef SERIAL
  Serial.print("Field "); Serial.print(field);
  Serial.print(" -> "); Serial.print(yy); Serial.print('/');
  Serial.print(mo); Serial.print('/'); Serial.print(dd); Serial.print(' ');
  Serial.print(hh); Serial.print(':'); Serial.print(mm); Serial.print(':');
  Serial.println(ss);
  #endif
}


byte daysInMonth(byte month, unsigned int year){
  static const byte days[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
  byte d = days[month - 1];
  if(month == 2 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0)){
    d = 29;
  }
  return d;
}

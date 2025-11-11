// ESP32 + WS2812B
#include <WiFi.h>
#include <Preferences.h>
#include <Adafruit_NeoMatrix.h>
#include <Adafruit_GFX.h>
#include <Adafruit_AHTX0.h>
#include <Adafruit_BMP280.h>
#include <time.h>

// ========== Налаштування ==========
#define DATA_PIN 2
#define MATRIX_WIDTH 32
#define MATRIX_HEIGHT 8
#define BRIGHTNESS 3

#define BTN_MODE 0
#define BTN_STEP 1

const char* ssid = "MyWiFi";
const char* password = "12345678";
const char* ntpServer = "pool.ntp.org";
const long gmtOffset_sec = 2 * 3600;
const int daylightOffset_sec = 0;

// ========== Об'єкти ==========
Adafruit_NeoMatrix matrix = Adafruit_NeoMatrix(
  MATRIX_WIDTH, MATRIX_HEIGHT, DATA_PIN,
  NEO_MATRIX_BOTTOM + NEO_MATRIX_LEFT + NEO_MATRIX_COLUMNS + NEO_MATRIX_PROGRESSIVE,
  NEO_GRB + NEO_KHZ800
);

Adafruit_AHTX0 aht;
Adafruit_BMP280 bmp;
Preferences prefs;

// ========== Місяці / дні ==========
const char* dayNamesFull[7] = {"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
const char* monthStr[12] = {"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};

// ========== Стан ==========
bool colonState = false;
bool wifiConnected = false;

time_t anchorEpoch = 0;
unsigned long anchorMillis = 0;

int manualDay = 1;
int manualMonth = 1;
int manualYear = 2025;
int editMode = 0;       // 0: normal, 1..5 edit
int editDigit = 0;      // which digit for year
int screenMode = 0;     // 0 clock,1 weather,2 calendar

const char* PREF_NS = "clockcfg";

// ========== Таймери та інтервали ==========
unsigned long lastColonToggle = 0;      // 0.5s toggle
unsigned long lastAnimStep = 0;         // ~40ms per anim step
const unsigned long animStepMs = 40;    // FPS ~25

// weather sensor read interval (heavy) — 2 min
unsigned long lastWeatherRead = 0;
const unsigned long weatherReadInterval = 120000UL; // 120000 ms = 2 min

// cached weather text + animation pos
String cachedWeatherText = "";
int weatherPos = MATRIX_WIDTH;
bool weatherNeedsScroll = false;

// calendar animation
String cachedCalendarText = "";
int calendarPos = MATRIX_WIDTH;
bool calendarNeedsScroll = false;

// ========== Малі шрифти ==========
const uint8_t digit5x3[10][5] = {
  {0b111,0b101,0b101,0b101,0b111},{0b010,0b110,0b010,0b010,0b111},
  {0b111,0b001,0b111,0b100,0b111},{0b111,0b001,0b111,0b001,0b111},
  {0b101,0b101,0b111,0b001,0b001},{0b111,0b100,0b111,0b001,0b111},
  {0b111,0b100,0b111,0b101,0b111},{0b111,0b001,0b010,0b010,0b010},
  {0b111,0b101,0b111,0b101,0b111},{0b111,0b101,0b111,0b001,0b111}
};

// ========== Кольори ==========
const uint32_t COLOR_DAY = matrix.Color(150,255,150);
const uint32_t COLOR_RED = matrix.Color(255,0,0);
const uint32_t COLOR_YELLOW = matrix.Color(255,255,0);
const uint32_t COLOR_BLUE = matrix.Color(0,180,255);
const uint32_t COLOR_WHITE = matrix.Color(255,255,255);

// ========== Функції ==========
void drawMiniDigit5x3(int x,int y,int num,uint16_t color){
  if(num<0||num>9) return;
  for(int row=0;row<5;row++){
    uint8_t line=digit5x3[num][row];
    for(int col=0;col<3;col++){
      if(line & (1<<(2-col))) matrix.drawPixel(x+col,y+row,color);
    }
  }
}

void saveManualToPrefs(){
  prefs.begin(PREF_NS,false);
  prefs.putInt("day",manualDay);
  prefs.putInt("month",manualMonth);
  prefs.putInt("year",manualYear);
  prefs.putULong("anchorEpoch",(unsigned long)anchorEpoch);
  prefs.putULong("anchorMillis",anchorMillis);
  prefs.end();
}

void loadPrefs(){
  prefs.begin(PREF_NS,true);
  manualDay=prefs.getInt("day",manualDay);
  manualMonth=prefs.getInt("month",manualMonth);
  manualYear=prefs.getInt("year",manualYear);
  unsigned long ae=prefs.getULong("anchorEpoch",0);
  unsigned long am=prefs.getULong("anchorMillis",0);
  prefs.end();
  if(ae!=0){anchorEpoch=(time_t)ae; anchorMillis=am;}
  else {anchorEpoch=time(NULL); anchorMillis=millis();}
}

// IMPORTANT: NTP won't overwrite while editing
bool tryGetLocalTime(struct tm &out){
  if(editMode != 0 || !wifiConnected || !getLocalTime(&out)) {
    unsigned long elapsedMs=millis()-anchorMillis;
    time_t current=anchorEpoch + (elapsedMs/1000);
    localtime_r(&current,&out);
    if(editMode>=3){
      out.tm_mday = manualDay;
      out.tm_mon = manualMonth-1;
      out.tm_year = manualYear-1900;
    }
    return false;
  }
  return true;
}

void setAnchorFromTm(const struct tm &tmn){
  struct tm tmp = tmn;
  time_t t = mktime(&tmp);
  if(t != (time_t)-1){
    anchorEpoch = t;
    anchorMillis = millis();
    saveManualToPrefs();
  }
}

bool wasPressed(int pin){
  static unsigned long lastButtonDebounce=0;
  if(digitalRead(pin)==LOW){
    if(millis()-lastButtonDebounce>200){
      lastButtonDebounce=millis();
      return true;
    }
  }
  return false;
}

// ========== Відображення ==========
void showClockScreen(const struct tm &tmn){
  matrix.fillScreen(0);
  char hs[3], ms[3];
  snprintf(hs,sizeof(hs),"%02d",tmn.tm_hour);
  snprintf(ms,sizeof(ms),"%02d",tmn.tm_min);

  matrix.setTextColor(COLOR_DAY);
  matrix.setCursor(0,0); matrix.print(hs);
  if(colonState){ matrix.drawPixel(12,2,COLOR_DAY); matrix.drawPixel(12,5,COLOR_DAY); }
  matrix.setCursor(14,0); matrix.print(ms);

  int secTens = tmn.tm_sec/10, secOnes = tmn.tm_sec%10;
  drawMiniDigit5x3(26,0,secTens,COLOR_YELLOW);
  drawMiniDigit5x3(29,3,secOnes,COLOR_BLUE);

  if(editMode==1){ for(int x=0;x<12;x++) matrix.drawPixel(x,7,COLOR_RED); } // hour edit
  else if(editMode==2){ for(int x=14;x<26;x++) matrix.drawPixel(x,7,COLOR_RED); } // min edit

  matrix.show();
}

void showDayScreen(){
  matrix.fillScreen(0);
  char buf[3]; snprintf(buf,sizeof(buf),"%02d",manualDay);
  matrix.setTextColor(COLOR_DAY);
  matrix.setCursor(10,1); matrix.print(buf);
  for(int x=8;x<24;x++) matrix.drawPixel(x,7,COLOR_RED);
  matrix.show();
}

void showMonthScreen(){
  matrix.fillScreen(0);
  matrix.setTextColor(COLOR_DAY);
  matrix.setCursor(8,1); matrix.print(monthStr[manualMonth-1]);
  for(int x=6;x<26;x++) matrix.drawPixel(x,7,COLOR_RED);
  matrix.show();
}

void showYearScreen(){
  matrix.fillScreen(0);
  char ybuf[6]; snprintf(ybuf,sizeof(ybuf),"%04d",manualYear);
  matrix.setTextColor(COLOR_DAY);
  matrix.setCursor(5,1); matrix.print(ybuf);
  int cursorX = 5 + editDigit*3;
  for(int x=cursorX;x<cursorX+3;x++) matrix.drawPixel(x,7,COLOR_RED);
  matrix.show();
}

// ========== Weather: read sensors infrequently, animate cached text ==========
void updateCachedWeatherIfNeeded(){
  unsigned long now = millis();
  if(now - lastWeatherRead < weatherReadInterval && cachedWeatherText.length()>0) return; // still fresh

  // Read sensors (costly) only when needed
  sensors_event_t humidity, temp;
  aht.getEvent(&humidity, &temp);
  float pressure = 0;
  // BMP read can fail; guard it
  if(bmp.begin(0x76) || bmp.begin(0x77)) pressure = bmp.readPressure()/100.0F;
  else pressure = 0; // fallback

  cachedWeatherText = "T:" + String((int)temp.temperature) + char(223) +
                      " H:" + String((int)humidity.relative_humidity) + "%" +
                      " P:" + String((int)pressure) + "hPa";

  // determine whether we need scrolling
  int textPixels = cachedWeatherText.length()*6; // approx for built-in font
  weatherNeedsScroll = (textPixels > MATRIX_WIDTH);

  // reset pos if needed
  weatherPos = weatherNeedsScroll ? MATRIX_WIDTH : (MATRIX_WIDTH - textPixels)/2;
  lastWeatherRead = now;
}

void animateWeatherStep(){
  // called every animStepMs; only draws cachedWeatherText
  if(cachedWeatherText.length()==0) return;
  matrix.fillScreen(0);
  matrix.setCursor(weatherPos,0);
  matrix.setTextColor(COLOR_WHITE);
  matrix.print(cachedWeatherText);
  matrix.show();

  if(weatherNeedsScroll){
    weatherPos--;
    if(weatherPos < - (int)cachedWeatherText.length()*6) weatherPos = MATRIX_WIDTH;
  }
}

// ========== Calendar cached text per current tm, but animate per frame ==========
void updateCachedCalendar(const struct tm &tmn){
  // додаємо рік
  String text = String(dayNamesFull[tmn.tm_wday]) + " " +
                String(tmn.tm_mday) + " " +
                String(monthStr[tmn.tm_mon]) + " " +
                String(tmn.tm_year + 1900);  // рік

  if(text != cachedCalendarText){
    cachedCalendarText = text;
    int textPixels = cachedCalendarText.length()*6;  // приблизно для шрифту
    calendarNeedsScroll = (textPixels > MATRIX_WIDTH);
    calendarPos = calendarNeedsScroll ? MATRIX_WIDTH : (MATRIX_WIDTH - textPixels)/2;
  }
}

void animateCalendarStep(const struct tm &tmn){
  if(cachedCalendarText.length()==0) return;
  matrix.fillScreen(0);
  matrix.setCursor(calendarPos,0);
  matrix.setTextColor(COLOR_DAY);
  matrix.print(cachedCalendarText);
  matrix.show();

  if(calendarNeedsScroll){
    calendarPos--;
    if(calendarPos < - (int)cachedCalendarText.length()*6) calendarPos = MATRIX_WIDTH;
  }
}

// ========== Setup ==========
void setup(){
  Serial.begin(115200);
  matrix.begin();
  matrix.setBrightness(BRIGHTNESS);
  matrix.fillScreen(0); matrix.show();

  pinMode(BTN_MODE,INPUT_PULLUP);
  pinMode(BTN_STEP,INPUT_PULLUP);

  loadPrefs();

  // try wifi quickly (non-blocking style)
  WiFi.begin(ssid,password);
  unsigned long wstart=millis();
  while(WiFi.status()!=WL_CONNECTED && millis()-wstart<8000) delay(250);
  wifiConnected=(WiFi.status()==WL_CONNECTED);
  if(wifiConnected){
    configTime(gmtOffset_sec,daylightOffset_sec,ntpServer);
    struct tm tmnow;
    if(getLocalTime(&tmnow)) setAnchorFromTm(tmnow);
  }

  if(!aht.begin()) Serial.println("AHT init fail");
  // try start bmp once; actual reads guarded later
  bmp.begin(0x76) || bmp.begin(0x77);

  if(!anchorMillis) anchorMillis = millis();
  if(!anchorEpoch) anchorEpoch = time(NULL);

  // initialize cached weather/calendar so animation has data
  updateCachedWeatherIfNeeded();
  // calendar will be set in loop when tmn available
}

// ========== MAIN LOOP ==========
void loop(){
  unsigned long now = millis();

  // toggle colon every 500 ms independent of anim fps
  if(now - lastColonToggle >= 500){
    lastColonToggle = now;
    colonState = !colonState;
  }

  // get time (NTP suppressed during editMode)
  struct tm tmn;
  tryGetLocalTime(tmn);

  // BUTTON HANDLING (MODE / STEP)
  static unsigned long modePressStart = 0;
  static bool modePressed = false;
  if(digitalRead(BTN_MODE) == LOW){
    if(!modePressed){ modePressed = true; modePressStart = now; }
  } else {
    if(modePressed){
      unsigned long pressDuration = now - modePressStart;
      if(pressDuration < 700){ // short
        if(editMode == 0){
          screenMode = (screenMode + 1) % 3;
        } else {
          if(editMode == 5){
            editDigit = (editDigit + 1) % 4; // change digit
          } else {
            editMode++;
            if(editMode > 5) editMode = 0;
          }
        }
      } else { // long press: toggle edit enter/exit
        if(editMode == 0) {
          editMode = 1; // enter edit (hours)
        } else {
          // exit edit
          editMode = 0;
          editDigit = 0;
          // ensure anchor saved (already saved on each change, but keep safe)
          setAnchorFromTm(tmn);
        }
      }
      modePressed = false;
    }
  }

  if(wasPressed(BTN_STEP)){
    switch(editMode){
      case 1: // hour
        tmn.tm_hour = (tmn.tm_hour + 1) % 24;
        setAnchorFromTm(tmn);
        break;
      case 2: // minute
        tmn.tm_min = (tmn.tm_min + 1) % 60;
        setAnchorFromTm(tmn);
        break;
      case 3: // day
        manualDay++; if(manualDay > 31) manualDay = 1;
        tmn.tm_mday = manualDay;
        setAnchorFromTm(tmn);
        break;
      case 4: // month
        manualMonth++; if(manualMonth > 12) manualMonth = 1;
        tmn.tm_mon = manualMonth - 1;
        setAnchorFromTm(tmn);
        break;
      case 5: // year-digit
        {
          int digits[4];
          digits[0] = manualYear / 1000;
          digits[1] = (manualYear / 100) % 10;
          digits[2] = (manualYear / 10) % 10;
          digits[3] = manualYear % 10;
          digits[editDigit] = (digits[editDigit] + 1) % 10;
          manualYear = digits[0]*1000 + digits[1]*100 + digits[2]*10 + digits[3];
          tmn.tm_year = manualYear - 1900;
          tmn.tm_mon = manualMonth - 1;
          tmn.tm_mday = manualDay;
          setAnchorFromTm(tmn);
        }
        break;
      default:
        break;
    }
    saveManualToPrefs();
  }

  // ========== Non-blocking animation step (every animStepMs) ==========
  if(now - lastAnimStep >= animStepMs){
    lastAnimStep = now;

    // update cached weather only infrequently (heavy)
    updateCachedWeatherIfNeeded();

    // update calendar cached text from current tmn (light)
    updateCachedCalendar(tmn);

    // animate according to screenMode (draw will be done in specific funcs)
    if(editMode == 0){
      if(screenMode == 0){
        showClockScreen(tmn);
      } else if(screenMode == 1){
        animateWeatherStep();
      } else if(screenMode == 2){
        animateCalendarStep(tmn);
      }
    } else {
      // in edit mode show appropriate screen
      if(editMode <= 2) showClockScreen(tmn);
      else if(editMode == 3) showDayScreen();
      else if(editMode == 4) showMonthScreen();
      else if(editMode == 5) showYearScreen();
    }
  } // end anim step
}

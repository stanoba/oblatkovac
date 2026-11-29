#include <Arduino.h>
#include <HardwareSerial.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <Update.h>
#include <ArduinoOTA.h>
#include <esp_system.h>
#include <esp_freertos_hooks.h>
#include <time.h>
#include <esp_sntp.h>
#include "protocol.h"
#include "shared_config.h"
#include "firmware_version.h"
#include "languages/en.h"
#include "languages/sk.h"
#include "web_bundle.h"

// Opt-in latency log (WAFFLE_DEBUG_TIMING in shared_config.h): "[T] <millis> <event> <value>" on USB serial.
#if WAFFLE_DEBUG_TIMING
#define TIMING(label, value) do { Serial.print(F("[T] ")); Serial.print(millis()); Serial.print(F(" " label " ")); Serial.println(value); } while (0)
#else
#define TIMING(label, value) do { } while (0)
#endif

using namespace bridge;
static volatile uint32_t idleTicks = 0;
static uint32_t maxIdleTicks = 0;
static float cpuLoad = 0.0f;
static bool idleHook(void) { idleTicks++; return true; }
HardwareSerial nanoLink(1);
WebServer server(80);
DNSServer dns;
Preferences prefs;

struct Sample { uint32_t sec; int16_t temp10; int16_t set10; uint8_t heater; uint8_t lid; uint8_t run; };
struct Activity { uint32_t sec; uint32_t epoch; int32_t value; char type[20]; };
struct HeaterEvent { uint32_t sec; uint8_t state; uint8_t baseline; };
static Sample history[1080];
static Activity activities[100];
static HeaterEvent heaterEvents[200];
static uint16_t histHead=0, histCount=0, activityHead=0, activityCount=0;
static uint16_t heaterHead=0, heaterCount=0;
static uint32_t bootMs=0, configWaitStartedMs=0, lastSampleMs=0, lastControlMs=0, lastNanoFrameMs=0, lastHelloMs=0;
// Set when the Nano should hear about a change before the next 500 ms poll (lid moved, countdown second ticked).
static bool controlDue=false;
static uint32_t seq=0, lastNanoSeq=0, lastAckSeq=0, settingsCommandSeq=0, completed=0, openingEvents=0;
static float tempC=NAN;
static bool lidClosed=false, heaterOn=false, sensorFault=true, nanoUp=false, nanoHeartbeatReady=false, runEnabled=false;
static int targetC=WAFFLE_DEFAULT_TEMPERATURE_C, durationS=WAFFLE_DEFAULT_BAKE_TIME_S;
static uint8_t bakeState=0; // 0 idle, 1 countdown, 2 overtime
static bool initialPreheatDone=false;
// Set while the lid is open with a preheated plate (batter can be poured); closing it then starts the countdown.
// Without this the countdown would start by itself the moment preheating reaches the setpoint with a closed lid.
static bool bakeArmed=false;
static uint32_t bakeStartedMs=0, bakeElapsedS=0, overtimeS=0;
static uint32_t lidOpenStartMs=0;
static uint32_t settingsChangedMs=0;
static bool encoderTimeMode=false, settingsDirty=false;
static uint8_t encoderEditState=0; // as reported by the Nano: 0 not editing, 1 temperature, 2 time
static bool haveHeaterState=false;
static bool previousNanoUp=false;
static bool haveNanoSeq=false, nanoSessionStarted=false, lastAckOk=false, settingsSyncPending=false;
static uint64_t bakeDurationSum=0, lidOpenDurationSum=0;
static uint32_t bakeDurationN=0, lidOpenDurationN=0;
static uint32_t completedTimes[11]; static uint8_t completedTimesN=0, completedTimesHead=0;
static char rxLine[kMaxLineLength]; static uint8_t rxLen=0;
static bool apMode=false, updatePasswordSet=false, arduinoOtaStarted=false;
static bool stationConnecting=false;
static uint32_t stationStartedMs=0;
static bool stationWasConnected=false, wifiLedState=false, nanoLinkLogInitialized=false, lastLoggedNanoUp=false;
static uint32_t lastWifiLedMs=0;
static bool importTargetPending=false, importDurationPending=false;
static String uiPassword;
static String setupApSsid;
static String activeLanguage="en";
static String deviceHostname="oblatkovac";
static bool authEnabled=false, ntpEnabled=true, staticIpEnabled=false;
static String ntpServerName="pool.ntp.org", timezoneName="Europe/Bratislava", timeFormat="24";
static String staticIpText="", subnetText="255.255.255.0", gatewayText="", dnsText="";
static bool timeConfigStarted=false;

// Heater energy estimate, safety limits and baking statistics (all counted since boot).
static int coilW=800, autoOffMin=30;
// Not adjustable: heating stops this far above the highest settable temperature.
static const int safeTempC=WAFFLE_MAX_TEMPERATURE_C+10;
static String adminUser="admin";
// Time of the last successful NTP synchronisation (0 = none since boot); written by the SNTP callback.
static volatile uint32_t lastSyncEpoch=0;
static void onTimeSync(struct timeval *tv){lastSyncEpoch=(uint32_t)tv->tv_sec;}
static bool safetyTrip=false;
static uint32_t lastLidActivityMs=0;
static uint64_t heaterOnMs=0, readyMs=0, stableMs=0;
static uint32_t lastCycleDoneMs=0, cycleN=0, cycleSum=0, cycleMin=0, cycleMax=0;
static const uint32_t kMaxCycleS=300; // a longer gap between two wafers is a break, not a cycle
static uint32_t bakeLog[240]; static uint16_t bakeLogN=0, bakeLogHead=0;

static void sendNanoHello();
static void sendNanoState();
static void sendNanoSettings();

static uint8_t crc8(const char *s,size_t n){uint8_t c=0;while(n--){c^=(uint8_t)*s++;for(uint8_t b=0;b<8;b++)c=(c&0x80)?(uint8_t)((c<<1)^0x07):(uint8_t)(c<<1);}return c;}
static void sendFrame(const char *payload){nanoLink.print(payload);nanoLink.print('*');char h[3];snprintf(h,sizeof(h),"%02X",crc8(payload,strlen(payload)));nanoLink.println(h);
#if WAFFLE_DEBUG
  Serial.printf("[ESP TX] %s*%s\n",payload,h);
#endif
}
static bool validFrame(char *s){char *p=strrchr(s,'*');if(!p||strlen(p)!=3)return false;if(crc8(s,p-s)!=(uint8_t)strtoul(p+1,nullptr,16))return false;*p='\0';return true;}
// One switch protects the web UI, the API and OTA. The user name is "admin" unless changed in Settings.
// Browsers use a session cookie; scripts may send an HTTP Basic header instead.
struct Session{char token[33];uint32_t createdMs;};
static Session sessions[4];
static const uint32_t kSessionTtlMs=12UL*60UL*60UL*1000UL;
static uint8_t loginFailures=0;
static uint32_t lastLoginFailureMs=0;
static bool constantTimeEquals(const String &a,const String &b){const size_t n=a.length(),m=b.length();uint8_t diff=(n!=m)?1:0;for(size_t i=0;i<n;i++)diff|=(uint8_t)(a[i]^(m?b[i%m]:0));return diff==0;}
// Non-blocking brute-force brake: 1 s after a failure, 30 s from the fifth one on.
static bool loginBlocked(){return loginFailures&&millis()-lastLoginFailureMs<(loginFailures<5?1000UL:30000UL);}
static void noteLoginFailure(){if(loginFailures<255)loginFailures++;lastLoginFailureMs=millis();}
static String cookieToken(){if(!server.hasHeader("Cookie"))return String();const String c=server.header("Cookie");int at=c.indexOf("wf_session=");if(at<0)return String();at+=11;const int end=c.indexOf(';',at);return end<0?c.substring(at):c.substring(at,end);}
static Session *findSession(){const String t=cookieToken();if(t.length()!=32)return nullptr;for(Session &s:sessions){if(!s.token[0])continue;if(millis()-s.createdMs>=kSessionTtlMs){s.token[0]=0;continue;}if(constantTimeEquals(t,String(s.token)))return &s;}return nullptr;}
static String createSession(){Session *slot=&sessions[0];for(Session &s:sessions){if(!s.token[0]){slot=&s;break;}if(millis()-s.createdMs>millis()-slot->createdMs)slot=&s;}snprintf(slot->token,sizeof(slot->token),"%08lx%08lx%08lx%08lx",(unsigned long)esp_random(),(unsigned long)esp_random(),(unsigned long)esp_random(),(unsigned long)esp_random());slot->createdMs=millis();return String(slot->token);}
static bool basicAuthOk(){if(!server.hasHeader("Authorization")||loginBlocked())return false;if(server.authenticate(adminUser.c_str(),uiPassword.c_str())){loginFailures=0;return true;}noteLoginFailure();return false;}
static bool isAuthenticated(){return !authEnabled||findSession()!=nullptr||basicAuthOk();}
// For API handlers: 401 without a WWW-Authenticate header, so browsers show no popup.
static bool authorized(){if(isAuthenticated())return true;server.send(401,"application/json","{\"error\":\"login_required\"}");return false;}
static void redirectTo(const String &location){server.sendHeader("Location",location);server.send(302,"text/plain","");}
// For HTML pages: send the visitor to the login page.
static bool pageAuthorized(const char *page){if(isAuthenticated())return true;redirectTo(String("/login?redir=")+page);return false;}
// getString() logs an error for a key that was never saved, so ask first.
static String prefString(const char *key,const String &def){return prefs.isKey(key)?prefs.getString(key,def):def;}
static uint32_t uptimeS(){return (millis()-bootMs)/1000;}
static String jsonEscape(const String &value);
static void setWifiLed(bool on){digitalWrite(8,(on==(WAFFLE_WIFI_LED_ACTIVE_HIGH!=0))?HIGH:LOW);} // Super Mini blue LED is active-low on GPIO8 by default; see WAFFLE_WIFI_LED_ACTIVE_HIGH.

static void addActivity(const char *type,int32_t value=0){Activity &a=activities[activityHead];a.sec=uptimeS();time_t now=time(nullptr);a.epoch=now>1600000000?(uint32_t)now:0;a.value=value;strncpy(a.type,type,sizeof(a.type)-1);a.type[sizeof(a.type)-1]='\0';activityHead=(activityHead+1)%100;if(activityCount<100)activityCount++;}
static uint8_t currentIndicatorState(){if(!runEnabled)return 0;return heaterOn?1:(initialPreheatDone?2:0);} // 0=idle (blue), 1=heating (red), 2=ready/target reached (green)
static void addHeaterEvent(uint32_t sec,uint8_t state,bool baseline=false){heaterEvents[heaterHead]={sec,state,(uint8_t)(baseline?1:0)};heaterHead=(heaterHead+1)%200;if(heaterCount<200)heaterCount++;}
static void addSample(){Sample &s=history[histHead];s.sec=uptimeS();s.temp10=isnan(tempC)?-32768:(int16_t)(tempC*10);s.set10=(int16_t)(targetC*10);s.heater=currentIndicatorState();s.lid=lidClosed?0:1;s.run=runEnabled?1:0;histHead=(histHead+1)%1080;if(histCount<1080)histCount++;}
static float avgBake(){return bakeDurationN?(float)bakeDurationSum/bakeDurationN:NAN;}
static float avgOpen(){return lidOpenDurationN?(float)lidOpenDurationSum/lidOpenDurationN:NAN;}
static float ratePerHour(){if(completedTimesN<2)return NAN;uint8_t intervals=completedTimesN-1;uint64_t sum=0;for(uint8_t i=0;i<intervals;i++){uint8_t a=(completedTimesHead+11-completedTimesN+i)%11;uint8_t b=(a+1)%11;sum+=(uint32_t)(completedTimes[b]-completedTimes[a]);}float mean=(float)sum/intervals;return mean>0?3600.0f/mean:NAN;}
static void noteCycle(uint32_t now){
  bakeLog[bakeLogHead]=now;bakeLogHead=(bakeLogHead+1)%240;if(bakeLogN<240)bakeLogN++;
  const uint32_t ms=millis();
  if(lastCycleDoneMs){const uint32_t c=(ms-lastCycleDoneMs)/1000;if(c<=kMaxCycleS){cycleSum+=c;if(!cycleN||c<cycleMin)cycleMin=c;if(c>cycleMax)cycleMax=c;cycleN++;}}
  lastCycleDoneMs=ms;
}
static void completeBake(){uint32_t now=uptimeS();noteCycle(now);uint32_t total=(millis()-bakeStartedMs)/1000;completed++;bakeDurationSum+=total;bakeDurationN++;completedTimes[completedTimesHead]=now;completedTimesHead=(completedTimesHead+1)%11;if(completedTimesN<11)completedTimesN++;addActivity("bake_complete",total);Serial.printf("[ESP] Bake completed: count=%lu, duration=%lu s\n",(unsigned long)completed,(unsigned long)total);bakeState=0;bakeElapsedS=0;overtimeS=0;}

static void parseNano(char *line){if(!validFrame(line)){Serial.printf("[ESP CRC ERR] %s\n",line);return;}char *save=nullptr;char *kind=strtok_r(line,",",&save);char *seqStr=strtok_r(nullptr,",",&save);if(!kind||!seqStr)return;
  if(!strcmp(kind,"ACK")){lastAckSeq=strtoul(seqStr,nullptr,10);char *result=strtok_r(nullptr,",",&save);lastAckOk=result&&!strcmp(result,"OK");if(!lastAckOk)Serial.printf("[ESP] Nano rejected command sequence %lu\n",(unsigned long)lastAckSeq);else{lastNanoFrameMs=millis();if(settingsSyncPending&&lastAckSeq==settingsCommandSeq)settingsSyncPending=false;}return;}
  if(strcmp(kind,"IO")&&strcmp(kind,"EV"))return;uint32_t incomingSeq=strtoul(seqStr,nullptr,10);if(haveNanoSeq&&(int32_t)(incomingSeq-lastNanoSeq)<=0){if((int32_t)(lastNanoSeq-incomingSeq)>50){lastNanoSeq=incomingSeq;}else{return;}}lastNanoSeq=incomingSeq;haveNanoSeq=true;lastNanoFrameMs=millis();
  if(!strcmp(kind,"IO")){char *t=strtok_r(nullptr,",",&save);char *closed=strtok_r(nullptr,",",&save);char *heat=strtok_r(nullptr,",",&save);char *fault=strtok_r(nullptr,",",&save);char *editMode=strtok_r(nullptr,",",&save);char *openS=strtok_r(nullptr,",",&save);char *nanoLinkFlag=strtok_r(nullptr,",",&save);char *legacyT=strtok_r(nullptr,",",&save);char *legacyD=strtok_r(nullptr,",",&save);
    bool wasClosed=lidClosed,wasHeater=heaterOn;if(t){float v=atof(t);tempC=(v<0||v>250)?NAN:v;}if(closed)lidClosed=atoi(closed)!=0;if(heat)heaterOn=atoi(heat)!=0;if(fault)sensorFault=atoi(fault)!=0;if(!haveHeaterState){addHeaterEvent(uptimeS(),currentIndicatorState(),true);haveHeaterState=true;}else if(wasHeater!=heaterOn){addHeaterEvent(uptimeS(),currentIndicatorState());addActivity(heaterOn?"heater_on":"heater_off");}
    if(runEnabled&&!initialPreheatDone&&!isnan(tempC)&&tempC>=targetC){initialPreheatDone=true;addHeaterEvent(uptimeS(),currentIndicatorState());addActivity("temp_reached",(int32_t)lroundf(tempC));}
    if(wasClosed&&!lidClosed){lidOpenStartMs=millis();openingEvents++;addActivity("lid_open");if(bakeState==2)completeBake();else {bakeState=0;bakeElapsedS=0;overtimeS=0;}}
    if(wasClosed!=lidClosed){lastLidActivityMs=millis();controlDue=true;TIMING("lid-rx",lidClosed);}
    if(!wasClosed&&lidClosed&&lidOpenStartMs){uint32_t d=(millis()-lidOpenStartMs)/1000;lidOpenDurationSum+=d;lidOpenDurationN++;addActivity("lid_closed",d);lidOpenStartMs=0;}
    if(legacyT&&legacyD){int lt=atoi(legacyT),ld=atoi(legacyD);if(lt>=WAFFLE_MIN_TEMPERATURE_C&&lt<=WAFFLE_MAX_TEMPERATURE_C&&ld>=WAFFLE_MIN_BAKE_TIME_S&&ld<=WAFFLE_MAX_BAKE_TIME_S){if(importTargetPending||targetC<WAFFLE_MIN_TEMPERATURE_C||targetC>WAFFLE_MAX_TEMPERATURE_C){targetC=lt;prefs.putInt("target",lt);importTargetPending=false;}if(importDurationPending||durationS<WAFFLE_MIN_BAKE_TIME_S||durationS>WAFFLE_MAX_BAKE_TIME_S){durationS=ld;prefs.putInt("duration",ld);importDurationPending=false;}}}
    if(editMode){encoderEditState=(uint8_t)atoi(editMode);encoderTimeMode=encoderEditState==2;}
    nanoHeartbeatReady=nanoLinkFlag&&atoi(nanoLinkFlag)!=0;
    if(openS&&atoi(openS)>0){} // duration is measured locally between stable transitions
  } else if(!strcmp(kind,"EV")){char *ev=strtok_r(nullptr,",",&save);if(ev&&!strcmp(ev,"START")){if(nanoUp&&!sensorFault){runEnabled=true;initialPreheatDone=(!isnan(tempC)&&tempC>=targetC);addHeaterEvent(uptimeS(),currentIndicatorState());addActivity("run_started");Serial.println(F("[ESP] Local START accepted"));}else Serial.println(F("[ESP] Local START rejected: Nano offline or sensor fault"));}else if(ev&&!strcmp(ev,"STOP")){runEnabled=false;bakeState=0;initialPreheatDone=false;addHeaterEvent(uptimeS(),currentIndicatorState());addActivity("run_stopped");Serial.println(F("[ESP] Local STOP received"));}else if(ev&&!strcmp(ev,"SET")){char *t=strtok_r(nullptr,",",&save);char *d=strtok_r(nullptr,",",&save);int newTarget=t?atoi(t):-1,newDuration=d?atoi(d):-1;if(!importTargetPending&&!importDurationPending&&newTarget>=WAFFLE_MIN_TEMPERATURE_C&&newTarget<=WAFFLE_MAX_TEMPERATURE_C&&newDuration>=WAFFLE_MIN_BAKE_TIME_S&&newDuration<=WAFFLE_MAX_BAKE_TIME_S){if(targetC!=newTarget){addActivity("target_changed",newTarget);if(newTarget>targetC&&tempC<newTarget)initialPreheatDone=false;}if(durationS!=newDuration)addActivity("time_changed",newDuration);targetC=newTarget;durationS=newDuration;settingsDirty=true;settingsChangedMs=millis();Serial.printf("[ESP] Nano settings changed: target=%d C, duration=%d s\n",targetC,durationS);}}else if(ev&&!strcmp(ev,"ENC")){char *deltaText=strtok_r(nullptr,",",&save);int delta=deltaText?atoi(deltaText):0;if(!importTargetPending&&!importDurationPending&&delta){if(encoderTimeMode){durationS=constrain(durationS+delta,WAFFLE_MIN_BAKE_TIME_S,WAFFLE_MAX_BAKE_TIME_S);addActivity("time_changed",durationS);}else{int nextTarget=constrain(targetC+delta,WAFFLE_MIN_TEMPERATURE_C,WAFFLE_MAX_TEMPERATURE_C);if(nextTarget>targetC&&tempC<nextTarget)initialPreheatDone=false;targetC=nextTarget;addActivity("target_changed",targetC);}settingsDirty=true;settingsChangedMs=millis();Serial.printf("[ESP] Encoder changed setting: target=%d C, duration=%d s\n",targetC,durationS);}}}
}
static void pollNano(){while(nanoLink.available()){char c=(char)nanoLink.read();if(c=='\n'||c=='\r'){if(rxLen){rxLine[rxLen]=0;
#if WAFFLE_DEBUG
Serial.printf("[ESP RX] %s\n",rxLine);
#endif
parseNano(rxLine);rxLen=0;}}else if(rxLen<sizeof(rxLine)-1)rxLine[rxLen++]=c;else rxLen=0;}}

static void updateBake(){uint32_t now=millis();if(!nanoUp||sensorFault||!runEnabled){bakeState=0;initialPreheatDone=false;bakeArmed=false;return;}if(!initialPreheatDone){if(!isnan(tempC)&&tempC>=targetC){initialPreheatDone=true;addHeaterEvent(uptimeS(),currentIndicatorState());addActivity("temp_reached",(int32_t)lroundf(tempC));}}if(!initialPreheatDone)bakeArmed=false;if(!lidClosed){if(initialPreheatDone)bakeArmed=true;if(bakeState==1){bakeState=0;}return;}if(bakeState==0){if(!bakeArmed)return;bakeArmed=false;bakeState=1;bakeStartedMs=now;TIMING("bake-start",durationS);bakeElapsedS=0;overtimeS=0;}
  // The set time may change during a bake, so countdown or overtime follows from the elapsed time on every pass.
  if(bakeState!=0){bakeElapsedS=(now-bakeStartedMs)/1000;const uint32_t limit=(uint32_t)durationS;if(bakeElapsedS>=limit){if(bakeState==1){bakeState=2;addActivity("timer_done",durationS);}overtimeS=bakeElapsedS-limit;}else{bakeState=1;overtimeS=0;}}}

static void sendNanoHello(){char out[32];snprintf(out,sizeof(out),"CMD,%lu,HELLO",(unsigned long)++seq);sendFrame(out);lastHelloMs=millis();nanoSessionStarted=true;haveNanoSeq=false;}
// Seconds shown as remaining: whole seconds still to go, rounded down, so the number changes as soon as the bake
// starts. It reads 0 during the last second; the bake still ends (and beeps) after the full set time.
static uint32_t remainingS(){return bakeState==1&&bakeElapsedS<(uint32_t)durationS?(uint32_t)durationS-bakeElapsedS-1:0;}
// IP field of STATE: eight hex digits (first octet first), prefixed with 'P' (not a hex digit) for the setup network, "0" when there is none.
static void nanoIpField(char *out,size_t size){IPAddress ip;const char *prefix="";if(WiFi.status()==WL_CONNECTED)ip=WiFi.localIP();else if(apMode){ip=WiFi.softAPIP();prefix="P";}else{snprintf(out,size,"0");return;}snprintf(out,size,"%s%02X%02X%02X%02X",prefix,ip[0],ip[1],ip[2],ip[3]);}
static void sendNanoState(){char ipText[12];nanoIpField(ipText,sizeof(ipText));uint32_t rem=remainingS();int sT=constrain(targetC,WAFFLE_MIN_TEMPERATURE_C,WAFFLE_MAX_TEMPERATURE_C),sD=constrain(durationS,WAFFLE_MIN_BAKE_TIME_S,WAFFLE_MAX_BAKE_TIME_S);char out[kMaxLineLength];snprintf(out,sizeof(out),"CMD,%lu,STATE,%d,%d,%u,%lu,%lu,%lu,%u,%s",(unsigned long)++seq,sT,sD,runEnabled?1:0,(unsigned long)completed,(unsigned long)rem,(unsigned long)overtimeS,(unsigned)bakeState,ipText);sendFrame(out);}
static void sendNanoSettings(){settingsCommandSeq=++seq;int sT=constrain(targetC,WAFFLE_MIN_TEMPERATURE_C,WAFFLE_MAX_TEMPERATURE_C),sD=constrain(durationS,WAFFLE_MIN_BAKE_TIME_S,WAFFLE_MAX_BAKE_TIME_S);char out[48];snprintf(out,sizeof(out),"CMD,%lu,SET,%d,%d",(unsigned long)settingsCommandSeq,sT,sD);sendFrame(out);}

static float energyWh(){return (float)((double)heaterOnMs*coilW/3600000.0);}
// Wafers finished in each of the last six 10-minute windows, oldest first.
static String per10Json(){uint16_t n[6]={0,0,0,0,0,0};const uint32_t now=uptimeS();for(uint16_t i=0;i<bakeLogN;i++){const uint32_t age=now-bakeLog[i];if(age<3600)n[5-age/600]++;}String j="[";for(uint8_t i=0;i<6;i++){if(i)j+=',';j+=String(n[i]);}return j+"]";}
static void stopForSafety(const char *type,int32_t value){runEnabled=false;bakeState=0;bakeElapsedS=0;overtimeS=0;initialPreheatDone=false;addHeaterEvent(uptimeS(),currentIndicatorState());addActivity(type,value);Serial.printf("[ESP] Heating stopped: %s (%ld)\n",type,(long)value);lastControlMs=0;}
// Adds up heater-on time and temperature stability, and enforces the temperature limit and auto-off.
static void updateGuards(){
  static uint32_t lastMs=0;static bool wasRun=false;
  const uint32_t now=millis(),dt=lastMs?now-lastMs:0;lastMs=now;
  if(nanoUp&&heaterOn)heaterOnMs+=dt;
  if(runEnabled&&initialPreheatDone&&nanoUp&&!sensorFault&&!isnan(tempC)){readyMs+=dt;if(fabsf(tempC-targetC)<=5.0f)stableMs+=dt;}
  if(runEnabled&&!wasRun){safetyTrip=false;lastLidActivityMs=now;}
  if(runEnabled&&!isnan(tempC)&&tempC>=safeTempC){safetyTrip=true;stopForSafety("overtemp_stop",(int32_t)lroundf(tempC));}
  else if(runEnabled&&autoOffMin>0&&now-lastLidActivityMs>=(uint32_t)autoOffMin*60000UL)stopForSafety("auto_off",autoOffMin);
  wasRun=runEnabled;
}

static const char *resetReasonName(){switch(esp_reset_reason()){case ESP_RST_POWERON:return "Power-on";case ESP_RST_EXT:return "External";case ESP_RST_SW:return "Software";case ESP_RST_PANIC:return "Panic";case ESP_RST_INT_WDT:return "Interrupt watchdog";case ESP_RST_TASK_WDT:return "Task watchdog";case ESP_RST_WDT:return "Watchdog";case ESP_RST_DEEPSLEEP:return "Deep sleep";case ESP_RST_BROWNOUT:return "Brownout";case ESP_RST_SDIO:return "SDIO";default:return "Unknown";}}
static String statusJson(){
  String ip=(apMode?WiFi.softAPIP():WiFi.localIP()).toString();
  String ssid=WiFi.status()==WL_CONNECTED?WiFi.SSID():String("");
  String subnet=staticIpEnabled?subnetText:WiFi.subnetMask().toString();
  String gateway=staticIpEnabled?gatewayText:WiFi.gatewayIP().toString();
  String dnsServer=staticIpEnabled?dnsText:WiFi.dnsIP(0).toString();
  struct tm tmNow;bool timeSynced=getLocalTime(&tmNow,0);time_t epoch=timeSynced?mktime(&tmNow):0;
  String j;j.reserve(2100);
  j="{\"temp\":"+(isnan(tempC)?String("null"):String(tempC,1))+",\"target\":"+String(targetC)+",\"duration\":"+String(durationS)+",\"minTemp\":"+String(WAFFLE_MIN_TEMPERATURE_C)+",\"maxTemp\":"+String(WAFFLE_MAX_TEMPERATURE_C)+",\"minTime\":"+String(WAFFLE_MIN_BAKE_TIME_S)+",\"maxTime\":"+String(WAFFLE_MAX_BAKE_TIME_S);
  j+=",\"auth\":"+String(authEnabled?"true":"false")+",\"ntpEnabled\":"+String(ntpEnabled?"true":"false")+",\"ntpServer\":\""+jsonEscape(ntpServerName)+"\",\"timezone\":\""+jsonEscape(timezoneName)+"\",\"timeFormat\":\""+timeFormat+"\",\"timeSynced\":"+String(timeSynced?"true":"false")+",\"epoch\":"+String((uint32_t)epoch);
  j+=",\"staticIpEnabled\":"+String(staticIpEnabled?"true":"false")+",\"staticIp\":\""+jsonEscape(staticIpText.length()?staticIpText:ip)+"\",\"subnet\":\""+jsonEscape(staticIpEnabled?subnetText:subnet)+"\",\"gateway\":\""+jsonEscape(staticIpEnabled?gatewayText:gateway)+"\",\"dns\":\""+jsonEscape(staticIpEnabled?dnsText:dnsServer)+"\",\"currentSubnet\":\""+subnet+"\",\"currentGateway\":\""+gateway+"\",\"currentDns\":\""+dnsServer+"\"";
  j+=",\"encoderMode\":"+String(encoderEditState==2?"\"time\"":(encoderEditState==1?"\"temperature\"":"\"none\""))+",\"nanoAckSeq\":"+String(lastAckSeq)+",\"nanoAckOk\":"+String(lastAckOk?"true":"false")+",\"heater\":"+String(heaterOn?"true":"false")+",\"lidClosed\":"+String(lidClosed?"true":"false")+",\"nanoOnline\":"+String(nanoUp?"true":"false")+",\"fault\":"+String(sensorFault?"true":"false")+",\"run\":"+String(runEnabled?"true":"false")+",\"count\":"+String(completed)+",\"remaining\":"+String(remainingS())+",\"overtime\":"+String(overtimeS);
  j+=",\"bakeAvg\":"+(isnan(avgBake())?String("null"):String(avgBake(),1))+",\"openAvg\":"+(isnan(avgOpen())?String("null"):String(avgOpen(),1))+",\"rate\":"+(isnan(ratePerHour())?String("null"):String(ratePerHour(),1))+",\"uptime\":"+String(uptimeS())+",\"wifiConnected\":"+String(WiFi.status()==WL_CONNECTED?"true":"false")+",\"wifiSsid\":\""+jsonEscape(ssid)+"\",\"wifiRssi\":"+String(WiFi.status()==WL_CONNECTED?WiFi.RSSI():0)+",\"ip\":\""+ip+"\",\"hostname\":\""+jsonEscape(deviceHostname)+"\"";
  float chipT=temperatureRead();
  j+=",\"bakeState\":"+String(bakeState)+",\"preheated\":"+String(initialPreheatDone?"true":"false")+",\"lidOpenS\":"+String(!lidClosed&&lidOpenStartMs?(millis()-lidOpenStartMs)/1000:0)+",\"safetyTrip\":"+String(safetyTrip?"true":"false");
  j+=",\"coilW\":"+String(coilW)+",\"adminUser\":\""+jsonEscape(adminUser)+"\",\"lastSync\":"+String((uint32_t)lastSyncEpoch)+",\"safeTemp\":"+String(safeTempC)+",\"autoOffMin\":"+String(autoOffMin);
  j+=",\"heaterOnS\":"+String((uint32_t)(heaterOnMs/1000))+",\"energyWh\":"+String(energyWh(),1);
  j+=",\"cycleAvg\":"+(cycleN?String((float)cycleSum/cycleN,1):String("null"))+",\"cycleMin\":"+(cycleN?String(cycleMin):String("null"))+",\"cycleMax\":"+(cycleN?String(cycleMax):String("null"));
  j+=",\"stability\":"+(readyMs?String((float)((double)stableMs*100.0/readyMs),1):String("null"))+",\"per10\":"+per10Json();
  j+=",\"freeHeap\":"+String(ESP.getFreeHeap())+",\"minFreeHeap\":"+String(ESP.getMinFreeHeap())+",\"maxAllocHeap\":"+String(ESP.getMaxAllocHeap())+",\"cpuMhz\":"+String(ESP.getCpuFreqMHz())+",\"cpuLoad\":"+String(cpuLoad,1)+",\"flashSize\":"+String(ESP.getFlashChipSize())+",\"sketchFree\":"+String(ESP.getFreeSketchSpace())+",\"chip\":\""+String(ESP.getChipModel())+"\",\"chipRevision\":"+String(ESP.getChipRevision())+",\"chipTemp\":"+(isnan(chipT)?String("null"):String(chipT,1))+",\"resetReason\":\""+String(resetReasonName())+"\"}";
  return j;
}
static void sendStatus(){if(!authorized())return;server.send(200,"application/json",statusJson());}
static void sendHistory(){if(!authorized())return;uint32_t from=server.hasArg("from")?(uint32_t)server.arg("from").toInt():0;String j="{\"samples\":[";bool first=true;uint16_t start=(histHead+1080-histCount)%1080;for(uint16_t i=0;i<histCount;i++){Sample &s=history[(start+i)%1080];if(from&&s.sec<=from)continue;if(!first)j+=',';first=false;j+="["+String(s.sec)+","+(s.temp10==-32768?String("null"):String(s.temp10/10.0f,1))+","+String(s.set10/10.0f,1)+","+String(s.heater)+","+String(s.lid)+"]";}j+="]}";server.send(200,"application/json",j);}
static void sendEvents(){if(!authorized())return;String j="{\"activities\":[";uint16_t start=(activityHead+100-activityCount)%100;for(uint16_t i=0;i<activityCount;i++){Activity &a=activities[(start+i)%100];if(i)j+=',';j+="{\"sec\":"+String(a.sec)+",\"epoch\":"+String(a.epoch)+",\"type\":\""+String(a.type)+"\",\"value\":"+String(a.value)+"}";}j+="],\"heater\":[";bool f=true;start=(heaterHead+200-heaterCount)%200;for(uint16_t i=0;i<heaterCount;i++){HeaterEvent &e=heaterEvents[(start+i)%200];if(!f)j+=',';f=false;j+="["+String(e.sec)+","+String(e.state)+","+String(e.baseline)+"]";}j+="]}";server.send(200,"application/json",j);}

static const char FAVICON[] PROGMEM=R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 -3 48 48"><defs><linearGradient id="g" x1="0" y1="0" x2="48" y2="48" gradientUnits="userSpaceOnUse"><stop offset="0" stop-color="#77b243"/><stop offset="1" stop-color="#00b3ba"/></linearGradient></defs><g fill="none" stroke="url(#g)" stroke-linecap="round"><circle cx="20" cy="24" r="17" stroke-width="3.6"/><path stroke-width="2.4" d="M11.5 15.5l17 17M15.9 11.9l16.2 16.2M7.9 19.9l16.2 16.2M28.5 15.5l-17 17M24.1 11.9L7.9 28.1M32.1 19.9L15.9 36.1"/><path stroke-width="3.2" d="M27 3.2A22 22 0 0 1 40.8 17M31.5-1A28 28 0 0 1 45 12.5"/></g></svg>)SVG";


// Dashboard, settings, Wi-Fi setup and sign-in are views of one gzipped page; the script picks the view from the URL.
static void sendApp(){server.sendHeader("Content-Encoding","gzip");server.sendHeader("Cache-Control","no-store");server.send_P(200,"text/html; charset=utf-8",(PGM_P)WEB_APP_GZ,WEB_APP_GZ_LEN);}
static void handleRoot(){
  const bool settings=server.uri()=="/settings";
  // On the setup network a visitor who is not signed in goes straight to Wi-Fi setup.
  if(apMode&&!settings&&!isAuthenticated()){redirectTo("/wifi");return;}
  if(!pageAuthorized(settings?"/settings":"/"))return;
  sendApp();
}
static void handleWifi(){if(!apMode&&!pageAuthorized("/wifi"))return;sendApp();}
static void handleSaveWifi(){if(!apMode&&!authorized())return;prefs.putString("ssid",server.arg("ssid"));prefs.putString("wifiPass",server.arg("pass"));Serial.printf("[ESP] Saved Wi-Fi network '%s'; rebooting\n",server.arg("ssid").c_str());server.send(200,"text/plain","Saved. Restarting…");delay(500);ESP.restart();}
static void handleLanguage(){
  if(server.method()==HTTP_POST){String requested=server.arg("language");if(requested!="sk"&&requested!="en"){server.send(400,"application/json","{\"error\":\"Unsupported language\"}");return;}activeLanguage=requested;prefs.putString("language",activeLanguage);Serial.printf("[ESP] UI language set to %s\n",activeLanguage.c_str());}
  server.send(200,"application/json",String("{\"language\":\"")+activeLanguage+"\"}");
}
static void handleTranslations(){String requested=server.arg("lang");if(requested=="sk")server.send_P(200,"application/json; charset=utf-8",UI_LANGUAGE_SK);else server.send_P(200,"application/json; charset=utf-8",UI_LANGUAGE_EN);}
static String jsonEscape(const String &value){String out;out.reserve(value.length()+8);for(size_t i=0;i<value.length();i++){char c=value[i];if(c=='"'||c=='\\'){out+='\\';out+=c;}else if(c=='\n')out+="\\n";else if(c=='\r')out+="\\r";else if((uint8_t)c>=0x20)out+=c;}return out;}
static bool wifiScanRunning=false;
static void handleWifiScan(){
  if(!apMode&&!authorized())return;
  if(server.hasArg("start")&&!wifiScanRunning){
    Serial.println(F("[ESP] Scanning nearby Wi-Fi networks"));
    int result=WiFi.scanNetworks(true);
    wifiScanRunning=(result==WIFI_SCAN_RUNNING);
    if(result>=0)wifiScanRunning=false;
  }
  int count=WiFi.scanComplete();
  if(count==WIFI_SCAN_RUNNING){server.send(200,"application/json","{\"state\":\"scanning\",\"networks\":[]}");return;}
  if(count<0){
    Serial.printf("[ESP] Wi-Fi scan failed (%d)\n",count);
    wifiScanRunning=false;WiFi.scanDelete();server.send(200,"application/json","{\"state\":\"failed\",\"networks\":[]}");return;
  }
  String json="{\"state\":\"done\",\"networks\":[";bool first=true;
  for(int i=0;i<count;i++){
    String ssid=WiFi.SSID(i);if(!ssid.length())continue;if(!first)json+=',';first=false;
    json+="{\"ssid\":\""+jsonEscape(ssid)+"\",\"rssi\":"+String(WiFi.RSSI(i))+",\"secure\":"+String(WiFi.encryptionType(i)!=WIFI_AUTH_OPEN?"true":"false")+"}";
  }
  json+="]}";Serial.printf("[ESP] Wi-Fi scan complete: %d networks\n",count);
  WiFi.scanDelete();wifiScanRunning=false;server.send(200,"application/json",json);
}
static void handleSet(){if(!authorized())return;int t=server.arg("target").toInt(),d=server.arg("duration").toInt();if(t<WAFFLE_MIN_TEMPERATURE_C||t>WAFFLE_MAX_TEMPERATURE_C||d<WAFFLE_MIN_BAKE_TIME_S||d>WAFFLE_MAX_BAKE_TIME_S){String error="Temperature "+String(WAFFLE_MIN_TEMPERATURE_C)+"-"+String(WAFFLE_MAX_TEMPERATURE_C)+" C, time "+String(WAFFLE_MIN_BAKE_TIME_S)+"-"+String(WAFFLE_MAX_BAKE_TIME_S)+" s";server.send(400,"text/plain",error);return;}if(targetC!=t)addActivity("target_changed",t);if(durationS!=d)addActivity("time_changed",d);targetC=t;durationS=d;prefs.putInt("target",t);prefs.putInt("duration",d);settingsDirty=false;settingsSyncPending=true;Serial.printf("[ESP] Settings saved: target=%d C, duration=%d s\n",targetC,durationS);lastControlMs=0;server.send(200,"application/json","{\"ok\":true}");}
static void handleControl(){if(!authorized())return;String c=server.arg("cmd");if(c=="STOP"){runEnabled=false;bakeState=0;initialPreheatDone=false;addHeaterEvent(uptimeS(),currentIndicatorState());addActivity("run_stopped");Serial.println(F("[ESP] Web STOP accepted"));if(nanoUp)lastControlMs=0;server.send(200,"application/json","{\"ok\":true}");}else if(c=="RUN"){if(!nanoUp||sensorFault){Serial.println(F("[ESP] Web START rejected: Nano offline or sensor fault"));server.send(409,"application/json","{\"ok\":false,\"error\":\"Nano offline or sensor fault\"}");return;}runEnabled=true;initialPreheatDone=(!isnan(tempC)&&tempC>=targetC);addHeaterEvent(uptimeS(),currentIndicatorState());addActivity("run_started");Serial.println(F("[ESP] Web START accepted"));if(nanoUp)lastControlMs=0;server.send(200,"application/json","{\"ok\":true}");}else server.send(400,"text/plain","Unknown command");}
static String timezoneRule(const String &zone){if(zone=="Europe/Bratislava"||zone=="Europe/Prague"||zone=="Europe/Berlin")return "CET-1CEST,M3.5.0,M10.5.0/3";if(zone=="Europe/London")return "GMT0BST,M3.5.0/1,M10.5.0";if(zone=="America/New_York")return "EST5EDT,M3.2.0,M11.1.0";if(zone=="America/Los_Angeles")return "PST8PDT,M3.2.0,M11.1.0";if(zone=="Asia/Tokyo")return "JST-9";return "UTC0";}
static void configureTime(){String rule=timezoneRule(timezoneName);setenv("TZ",rule.c_str(),1);tzset();timeConfigStarted=false;if(ntpEnabled&&WiFi.status()==WL_CONNECTED){configTzTime(rule.c_str(),ntpServerName.c_str());timeConfigStarted=true;}}
static bool validHostname(String host){host.trim();if(!host.length()||host.length()>32||host[0]=='-'||host[host.length()-1]=='-')return false;for(size_t i=0;i<host.length();i++){char c=host[i];if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'))return false;}return true;}
// getEfuseMac() holds the first MAC octet in the lowest byte, so the last two octets are bits 32-47.
static String macSuffix(){const uint64_t mac=ESP.getEfuseMac();char hex[5];snprintf(hex,sizeof(hex),"%02x%02x",(uint8_t)(mac>>32),(uint8_t)(mac>>40));return String(hex);}
static String defaultHostname(){return String("oblatkovac-")+macSuffix();}
// Suffix used by earlier firmware; a saved copy of it is replaced by the current default.
static String legacyHostname(){char host[24];snprintf(host,sizeof(host),"oblatkovac-%06x",(uint32_t)(ESP.getEfuseMac()&0xFFFFFF));return String(host);}
// Saved password for the Settings form. Only for signed-in clients, and never while login is off,
// because then anyone on the network could read it. Never part of status, metrics or logs.
static void handlePassword(){if(!authorized())return;server.sendHeader("Cache-Control","no-store");server.send(200,"application/json",String("{\"password\":\"")+(authEnabled?jsonEscape(uiPassword):String())+"\"}");}
static bool validUsername(const String &name){if(name.length()<3||name.length()>32)return false;for(size_t i=0;i<name.length();i++){const char c=name[i];if(!isalnum((unsigned char)c)&&c!='.'&&c!='_'&&c!='-')return false;}return true;}
static void sendSettingsError(const char *code){server.send(400,"application/json",String("{\"error\":\"")+code+"\"}");}
// Saves every panel of the Settings page. Everything is validated before anything is stored.
static void handleSaveSettings(){
  if(!authorized())return;
  if(!server.hasArg("authEnabled")||!server.hasArg("ntpEnabled")||!server.hasArg("staticIpEnabled")){sendSettingsError("invalid_request");return;}
  String host=server.arg("hostname"),ntp=server.arg("ntpServer");host.trim();ntp.trim();
  const String zone=server.arg("timezone"),format=server.arg("timeFormat"),password=server.arg("password");
  const String ipText=server.arg("staticIp"),maskText=server.arg("subnet"),gwText=server.arg("gateway"),dnsServerText=server.arg("dns");
  const bool useStatic=server.arg("staticIpEnabled")=="1",nextNtp=server.arg("ntpEnabled")=="1",nextAuth=server.arg("authEnabled")=="1";
  IPAddress ip,mask,gateway,dnsServer;
  if(!validHostname(host)){sendSettingsError("invalid_hostname");return;}
  if(useStatic&&(!ip.fromString(ipText)||!mask.fromString(maskText)||!gateway.fromString(gwText)||!dnsServer.fromString(dnsServerText))){sendSettingsError("invalid_ip_configuration");return;}
  if(!ntp.length()||ntp.length()>128||(format!="12"&&format!="24")||(zone!="Europe/Bratislava"&&zone!="Europe/Prague"&&zone!="Europe/Berlin"&&zone!="Europe/London"&&zone!="America/New_York"&&zone!="America/Los_Angeles"&&zone!="Asia/Tokyo"&&zone!="UTC")){sendSettingsError("invalid_time_settings");return;}
  const bool passwordChanged=password.length()&&password!=uiPassword;
  if(passwordChanged&&password.length()<8){sendSettingsError("password_too_short");return;}
  if(nextAuth&&!updatePasswordSet&&!password.length()){sendSettingsError("set_password_first");return;}
  const int nextCoil=server.hasArg("coilW")?server.arg("coilW").toInt():coilW;
  String nextUser=server.hasArg("adminUser")?server.arg("adminUser"):adminUser;nextUser.trim();
  if(!validUsername(nextUser)){sendSettingsError("invalid_username");return;}
  const int nextAutoOff=server.hasArg("autoOffMin")?server.arg("autoOffMin").toInt():autoOffMin;
  if(nextCoil<50||nextCoil>5000||nextAutoOff<0||nextAutoOff>240){sendSettingsError("invalid_heater_settings");return;}
  const bool netChanged=host!=deviceHostname||useStatic!=staticIpEnabled||(useStatic&&(ipText!=staticIpText||maskText!=subnetText||gwText!=gatewayText||dnsServerText!=dnsText));
  const bool timeChanged=nextNtp!=ntpEnabled||ntp!=ntpServerName||zone!=timezoneName||format!=timeFormat;
  const bool userChanged=nextUser!=adminUser;
  const bool authChanged=nextAuth!=authEnabled||passwordChanged||userChanged;
  if(nextCoil!=coilW){coilW=nextCoil;prefs.putInt("coilW",coilW);}
  if(nextAutoOff!=autoOffMin){autoOffMin=nextAutoOff;prefs.putInt("autoOffMin",autoOffMin);lastLidActivityMs=millis();}
  if(netChanged){
    deviceHostname=host;staticIpEnabled=useStatic;staticIpText=ipText;subnetText=maskText;gatewayText=gwText;dnsText=dnsServerText;
    prefs.putString("hostname",deviceHostname);prefs.putBool("staticIpEnabled",staticIpEnabled);prefs.putString("staticIp",staticIpText);prefs.putString("subnet",subnetText);prefs.putString("gateway",gatewayText);prefs.putString("dns",dnsText);
    addActivity("network_changed");
  }
  if(timeChanged){
    ntpEnabled=nextNtp;ntpServerName=ntp;timezoneName=zone;timeFormat=format;
    prefs.putBool("ntpEnabled",ntpEnabled);prefs.putString("ntpServer",ntpServerName);prefs.putString("timezone",timezoneName);prefs.putString("timeFormat",timeFormat);
    configureTime();addActivity("time_configured");
  }
  if(authChanged){
    if(userChanged){adminUser=nextUser;prefs.putString("uiUser",adminUser);}
    if(passwordChanged){uiPassword=password;prefs.putString("uiPass",password);updatePasswordSet=true;}
    authEnabled=nextAuth;prefs.putBool("auth",authEnabled);
    addActivity("security_changed");
  }
  // Network and login changes (including the ArduinoOTA password) take effect after a restart.
  const bool restart=netChanged||authChanged;
  server.send(200,"application/json",restart?"{\"ok\":true,\"restarting\":true}":"{\"ok\":true,\"restarting\":false}");
  if(restart){delay(250);ESP.restart();}
}
static void handleLoginPage(){if(isAuthenticated()){redirectTo("/");return;}sendApp();}
static void handleLoginSubmit(){
  if(!authEnabled){server.send(200,"application/json","{\"ok\":true}");return;}
  if(loginBlocked()){server.send(429,"application/json","{\"error\":\"too_many_attempts\"}");return;}
  const bool userOk=constantTimeEquals(server.arg("username"),adminUser);
  const bool passwordOk=constantTimeEquals(server.arg("password"),uiPassword);
  if(!userOk||!passwordOk){noteLoginFailure();server.send(401,"application/json","{\"error\":\"invalid_credentials\"}");return;}
  loginFailures=0;
  server.sendHeader("Set-Cookie","wf_session="+createSession()+"; Path=/; Max-Age=43200; HttpOnly; SameSite=Strict");
  server.send(200,"application/json","{\"ok\":true}");
}
static void handleVersion(){
  String j="{\"version\":\"" FIRMWARE_VERSION "\",\"buildDate\":\"" FIRMWARE_BUILD_DATE "\",\"buildTime\":\"" FIRMWARE_BUILD_TIME "\",\"auth\":";
  j+=authEnabled?"true":"false";j+=",\"apMode\":";j+=apMode?"true":"false";
  String ssid;if(WiFi.status()==WL_CONNECTED){if(apMode||isAuthenticated())ssid=WiFi.SSID();}else if(apMode)ssid=setupApSsid;
  j+=",\"ssid\":\""+jsonEscape(ssid)+"\"}";
  server.send(200,"application/json",j);
}
static void handleLogout(){Session *s=findSession();if(s)s->token[0]=0;server.sendHeader("Set-Cookie","wf_session=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");redirectTo("/login");}
static void handleMetrics(){String m="# HELP esp32_uptime_seconds Uptime since boot\n# TYPE esp32_uptime_seconds counter\nesp32_uptime_seconds "+String(uptimeS())+"\n";
  m+="# HELP esp32_heap_free_bytes Free heap bytes\n# TYPE esp32_heap_free_bytes gauge\nesp32_heap_free_bytes "+String(ESP.getFreeHeap())+"\n";
  m+="# HELP esp32_heap_total_bytes Total heap bytes\n# TYPE esp32_heap_total_bytes gauge\nesp32_heap_total_bytes "+String(ESP.getHeapSize())+"\n";
  m+="# HELP esp32_heap_min_free_bytes Minimum free heap since boot\n# TYPE esp32_heap_min_free_bytes gauge\nesp32_heap_min_free_bytes "+String(ESP.getMinFreeHeap())+"\n";
  m+="# HELP esp32_heap_max_alloc_bytes Largest heap block\n# TYPE esp32_heap_max_alloc_bytes gauge\nesp32_heap_max_alloc_bytes "+String(ESP.getMaxAllocHeap())+"\n";
  m+="# HELP esp32_cpu_frequency_mhz CPU frequency\n# TYPE esp32_cpu_frequency_mhz gauge\nesp32_cpu_frequency_mhz "+String(ESP.getCpuFreqMHz())+"\n";
  m+="# HELP esp32_reset_reason Reset reason enum value\n# TYPE esp32_reset_reason gauge\nesp32_reset_reason "+String((uint8_t)esp_reset_reason())+"\n";
  m+="# HELP esp32_flash_size_bytes Flash size\n# TYPE esp32_flash_size_bytes gauge\nesp32_flash_size_bytes "+String(ESP.getFlashChipSize())+"\n";
  m+="# HELP esp32_sketch_size_bytes Firmware image size\n# TYPE esp32_sketch_size_bytes gauge\nesp32_sketch_size_bytes "+String(ESP.getSketchSize())+"\n";
  m+="# HELP esp32_sketch_free_bytes OTA partition free size\n# TYPE esp32_sketch_free_bytes gauge\nesp32_sketch_free_bytes "+String(ESP.getFreeSketchSpace())+"\n";
  m+="# HELP esp32_wifi_connected WiFi station connected\n# TYPE esp32_wifi_connected gauge\nesp32_wifi_connected "+String(WiFi.status()==WL_CONNECTED?1:0)+"\n";
  m+="# HELP esp32_wifi_rssi_dbm WiFi RSSI\n# TYPE esp32_wifi_rssi_dbm gauge\nesp32_wifi_rssi_dbm "+String(WiFi.status()==WL_CONNECTED?WiFi.RSSI():0)+"\n";
  m+="# HELP oblatkovac_temperature_celsius Actual temperature\n# TYPE oblatkovac_temperature_celsius gauge\noblatkovac_temperature_celsius "+String(isnan(tempC)?0:tempC,1)+"\n";
  m+="# HELP oblatkovac_target_temperature_celsius Set temperature\n# TYPE oblatkovac_target_temperature_celsius gauge\noblatkovac_target_temperature_celsius "+String(targetC)+"\n";
  m+="# HELP oblatkovac_heater_on Heater state\n# TYPE oblatkovac_heater_on gauge\noblatkovac_heater_on "+String(heaterOn?1:0)+"\n";
  m+="# HELP oblatkovac_lid_open Lid open state\n# TYPE oblatkovac_lid_open gauge\noblatkovac_lid_open "+String(lidClosed?0:1)+"\n";
  m+="# HELP oblatkovac_nano_link_up Nano UART link state\n# TYPE oblatkovac_nano_link_up gauge\noblatkovac_nano_link_up "+String(nanoUp?1:0)+"\n";
  m+="# HELP oblatkovac_completed_bakes_total Completed bakes since boot\n# TYPE oblatkovac_completed_bakes_total counter\noblatkovac_completed_bakes_total "+String(completed)+"\n";
  m+="# HELP oblatkovac_open_events_total Lid opening events since boot\n# TYPE oblatkovac_open_events_total counter\noblatkovac_open_events_total "+String(openingEvents)+"\n";
  m+="# HELP oblatkovac_average_bake_duration_seconds Average completed bake duration incl overtime\n# TYPE oblatkovac_average_bake_duration_seconds gauge\noblatkovac_average_bake_duration_seconds "+String(isnan(avgBake())?0:avgBake(),1)+"\n";
  m+="# HELP oblatkovac_average_lid_open_seconds Average lid-open interval\n# TYPE oblatkovac_average_lid_open_seconds gauge\noblatkovac_average_lid_open_seconds "+String(isnan(avgOpen())?0:avgOpen(),1)+"\n";
  m+="# HELP oblatkovac_wafers_per_hour Estimated production rate\n# TYPE oblatkovac_wafers_per_hour gauge\noblatkovac_wafers_per_hour "+String(isnan(ratePerHour())?0:ratePerHour(),1)+"\n";
  m+="# HELP oblatkovac_heater_on_seconds_total Heater on time since boot\n# TYPE oblatkovac_heater_on_seconds_total counter\noblatkovac_heater_on_seconds_total "+String((uint32_t)(heaterOnMs/1000))+"\n";
  m+="# HELP oblatkovac_energy_estimated_wh_total Estimated heater energy since boot\n# TYPE oblatkovac_energy_estimated_wh_total counter\noblatkovac_energy_estimated_wh_total "+String(energyWh(),1)+"\n";
  m+="# HELP oblatkovac_heater_power_watts Configured heater power\n# TYPE oblatkovac_heater_power_watts gauge\noblatkovac_heater_power_watts "+String(coilW)+"\n";
  server.send(200,"text/plain; version=0.0.4; charset=utf-8",m);}

static bool otaUploadAllowed=false, otaUploadOk=false;
// Never sends a response: that is the job of handleUpdateDone() after the upload.
static void handleUpdateUpload(){
  HTTPUpload &u=server.upload();
  if(u.status==UPLOAD_FILE_START){
    otaUploadOk=false;otaUploadAllowed=isAuthenticated();
    if(!otaUploadAllowed)return;
    if(Update.isRunning())Update.abort();
    if(!Update.begin(UPDATE_SIZE_UNKNOWN))Update.printError(Serial);
    return;
  }
  if(!otaUploadAllowed)return;
  if(u.status==UPLOAD_FILE_WRITE){if(Update.isRunning()&&Update.write(u.buf,u.currentSize)!=u.currentSize)Update.printError(Serial);}
  else if(u.status==UPLOAD_FILE_END){if(Update.isRunning()&&Update.end(true)){otaUploadOk=true;Serial.println("OTA web update complete");}else Update.printError(Serial);}
  else if(u.status==UPLOAD_FILE_ABORTED){Update.abort();}
}
static void handleUpdateDone(){
  if(!authorized())return;
  const bool ok=otaUploadOk;otaUploadOk=false;
  if(!ok){server.send(500,"text/plain",Update.errorString());return;}
  server.send(200,"text/plain","Update complete; rebooting");delay(300);ESP.restart();
}
static void startPortal(){stationConnecting=false;stationWasConnected=false;apMode=true;WiFi.mode(WIFI_AP_STA);String suffix=macSuffix();suffix.toUpperCase();setupApSsid="Oblatkovac-Setup-"+suffix;WiFi.softAP(setupApSsid.c_str());dns.start(53,"*",WiFi.softAPIP());Serial.printf("[ESP] Setup AP '%s', address %s\n",setupApSsid.c_str(),WiFi.softAPIP().toString().c_str());}
static void handleReconfigureWifi(){if(!authorized())return;startPortal();String j="{\"ssid\":\""+jsonEscape(setupApSsid)+"\",\"ip\":\""+WiFi.softAPIP().toString()+"\"}";server.send(200,"application/json",j);}
static void handleTimeSync(){if(!authorized())return;if(!ntpEnabled){server.send(409,"application/json","{\"error\":\"ntp_disabled\"}");return;}configureTime();addActivity("time_synced");server.send(200,"application/json","{\"ok\":true}");}
static void handleRestart(){if(!authorized())return;addActivity("device_restart");server.send(200,"application/json","{\"ok\":true,\"restarting\":true}");delay(250);ESP.restart();}
static void handleForgetWifi(){if(!authorized())return;prefs.remove("ssid");prefs.remove("wifiPass");server.send(200,"application/json","{\"ok\":true,\"restarting\":true}");delay(250);ESP.restart();}
static void handleFactoryReset(){if(!authorized())return;prefs.clear();server.send(200,"application/json","{\"ok\":true,\"restarting\":true}");delay(250);ESP.restart();}
static void startNetwork(){String s=prefString("ssid","");String p=prefString("wifiPass","");WiFi.setHostname(deviceHostname.c_str());if(!s.length()){Serial.println(F("[ESP] No saved Wi-Fi; starting setup AP"));startPortal();return;}Serial.printf("[ESP] Connecting to Wi-Fi '%s'\n",s.c_str());apMode=false;stationConnecting=true;stationStartedMs=millis();WiFi.mode(WIFI_STA);if(staticIpEnabled){IPAddress ip,mask,gateway,dnsServer;if(ip.fromString(staticIpText)&&mask.fromString(subnetText)&&gateway.fromString(gatewayText)&&dnsServer.fromString(dnsText))WiFi.config(ip,gateway,mask,dnsServer);}WiFi.begin(s.c_str(),p.c_str());}
static void startArduinoOTAIfReady(){if(!apMode&&!arduinoOtaStarted&&WiFi.status()==WL_CONNECTED){if(authEnabled)ArduinoOTA.setPassword(uiPassword.c_str());ArduinoOTA.setHostname(deviceHostname.c_str());ArduinoOTA.begin();arduinoOtaStarted=true;Serial.println(F("[ESP] ArduinoOTA ready"));}}

void setup(){
  bootMs=millis();Serial.begin(115200);pinMode(8,OUTPUT);setWifiLed(false);lastWifiLedMs=millis();Serial.println(F("[ESP] Oblatkovac controller boot; USB log at 115200 baud"));Serial.printf("[ESP] Firmware v%s %s %s\n",FIRMWARE_VERSION,FIRMWARE_BUILD_DATE,FIRMWARE_BUILD_TIME);
  esp_register_freertos_idle_hook(idleHook);
  sntp_set_time_sync_notification_cb(onTimeSync);
  nanoLink.begin(kBaudRate,SERIAL_8N1,kEspRxPin,kEspTxPin);prefs.begin("waffle",false);activeLanguage=prefString("language","en");if(activeLanguage!="sk")activeLanguage="en";deviceHostname=prefString("hostname","");if(!deviceHostname.length()||deviceHostname=="oblatkovac"||deviceHostname==legacyHostname())deviceHostname=defaultHostname();staticIpEnabled=prefs.getBool("staticIpEnabled",false);staticIpText=prefString("staticIp","");subnetText=prefString("subnet","255.255.255.0");gatewayText=prefString("gateway","");dnsText=prefString("dns","");ntpEnabled=prefs.getBool("ntpEnabled",true);ntpServerName=prefString("ntpServer","pool.ntp.org");timezoneName=prefString("timezone","Europe/Bratislava");timeFormat=prefString("timeFormat","24");if(timeFormat!="12")timeFormat="24";configureTime();importTargetPending=!prefs.isKey("target");importDurationPending=!prefs.isKey("duration");targetC=prefs.getInt("target",WAFFLE_DEFAULT_TEMPERATURE_C);if(targetC<WAFFLE_MIN_TEMPERATURE_C||targetC>WAFFLE_MAX_TEMPERATURE_C)targetC=WAFFLE_DEFAULT_TEMPERATURE_C;durationS=prefs.getInt("duration",WAFFLE_DEFAULT_BAKE_TIME_S);if(durationS<WAFFLE_MIN_BAKE_TIME_S||durationS>WAFFLE_MAX_BAKE_TIME_S)durationS=WAFFLE_DEFAULT_BAKE_TIME_S;coilW=constrain(prefs.getInt("coilW",800),50,5000);adminUser=prefString("uiUser","admin");if(!validUsername(adminUser))adminUser="admin";autoOffMin=constrain(prefs.getInt("autoOffMin",30),0,240);uiPassword=prefString("uiPass","");updatePasswordSet=uiPassword.length()>0;// Migration from the separate "uiAuth"/"otaAuth" switches: either one turns the common switch on.
  authEnabled=prefs.isKey("auth")?prefs.getBool("auth",false):(prefs.getBool("uiAuth",false)||prefs.getBool("otaAuth",true));authEnabled=authEnabled&&updatePasswordSet;startNetwork();configWaitStartedMs=millis();
  server.on("/",HTTP_GET,handleRoot);server.on("/settings",HTTP_GET,handleRoot);server.on("/wifi",HTTP_GET,handleWifi);server.on("/savewifi",HTTP_POST,handleSaveWifi);
  server.on("/favicon.ico",HTTP_ANY,[]{server.sendHeader("Cache-Control","no-store");server.send_P(200,"image/svg+xml",FAVICON);});server.on("/favicon.svg",HTTP_GET,[]{server.sendHeader("Cache-Control","no-store");server.send_P(200,"image/svg+xml",FAVICON);});server.on("/api/wifi-scan",HTTP_GET,handleWifiScan);
  server.on("/api/version",HTTP_GET,handleVersion);server.on("/api/status",HTTP_GET,sendStatus);server.on("/api/history",HTTP_GET,sendHistory);server.on("/api/events",HTTP_GET,sendEvents);server.on("/api/language",HTTP_ANY,handleLanguage);server.on("/api/translations",HTTP_GET,handleTranslations);
  server.on("/api/settings",HTTP_POST,handleSet);server.on("/api/save-settings",HTTP_POST,handleSaveSettings);server.on("/api/password",HTTP_GET,handlePassword);server.on("/api/time-sync",HTTP_POST,handleTimeSync);server.on("/api/control",HTTP_GET,[]{server.send(405,"application/json","{\"error\":\"method_not_allowed\",\"expected\":\"POST\"}");});server.on("/api/control",HTTP_POST,handleControl);server.on("/login",HTTP_GET,handleLoginPage);server.on("/login",HTTP_POST,handleLoginSubmit);server.on("/logout",HTTP_GET,handleLogout);server.on("/api/reconfigure-wifi",HTTP_POST,handleReconfigureWifi);server.on("/api/restart",HTTP_POST,handleRestart);server.on("/api/wifi/forget",HTTP_POST,handleForgetWifi);server.on("/api/factory-reset",HTTP_POST,handleFactoryReset);server.on("/metrics",HTTP_GET,handleMetrics);
  server.on("/update",HTTP_GET,[]{redirectTo("/settings");});
  server.on("/update",HTTP_POST,handleUpdateDone,handleUpdateUpload);
  server.onNotFound([](){if(server.uri().startsWith("/api/")){server.send(404,"application/json","{\"error\":\"not_found\"}");return;}handleWifi();});
  static const char *kRequestHeaders[]={"Cookie"};server.collectHeaders(kRequestHeaders,1);
  server.begin();lastSampleMs=millis();lastControlMs=millis();Serial.println(F("[ESP] Web server ready; waiting for Nano UART and Wi-Fi"));}

void loop(){
  uint32_t now=millis();
  static uint32_t lastCpuCheckMs=0;if(now-lastCpuCheckMs>=1000){uint32_t ticks=idleTicks;idleTicks=0;if(ticks>maxIdleTicks)maxIdleTicks=ticks;if(maxIdleTicks>0){float idlePercent=(float)ticks*100.0f/(float)maxIdleTicks;cpuLoad=100.0f-idlePercent;if(cpuLoad<0.0f)cpuLoad=0.0f;if(cpuLoad>100.0f)cpuLoad=100.0f;}lastCpuCheckMs=now;}
  if(stationConnecting){if(WiFi.status()==WL_CONNECTED){stationConnecting=false;stationWasConnected=true;configureTime();Serial.printf("[ESP] Wi-Fi connected, IP %s, RSSI %d dBm\n",WiFi.localIP().toString().c_str(),WiFi.RSSI());}else if(now-stationStartedMs>=15000){Serial.println(F("[ESP] Wi-Fi connection timed out; starting setup AP"));startPortal();}}
  else if(!apMode&&WiFi.status()!=WL_CONNECTED){if(stationWasConnected)Serial.println(F("[ESP] Wi-Fi lost; retrying for 15 seconds"));stationWasConnected=false;stationConnecting=true;stationStartedMs=now;WiFi.reconnect();}
  if(apMode)dns.processNextRequest();pollNano();server.handleClient();pollNano();startArduinoOTAIfReady();if(arduinoOtaStarted)ArduinoOTA.handle();pollNano();
  now=millis();
  nanoUp=(lastNanoFrameMs>0)&&(now-lastNanoFrameMs<2000);
  if(!nanoLinkLogInitialized||nanoUp!=lastLoggedNanoUp){Serial.println(nanoUp?F("[ESP] Nano UART online"):F("[ESP] Nano UART offline; run disabled"));lastLoggedNanoUp=nanoUp;nanoLinkLogInitialized=true;}
  if(!nanoUp&&previousNanoUp){runEnabled=false;bakeState=0;bakeElapsedS=0;overtimeS=0;nanoSessionStarted=false;haveNanoSeq=false;}previousNanoUp=nanoUp;
  if(!apMode&&WiFi.status()==WL_CONNECTED){if(!wifiLedState){wifiLedState=true;setWifiLed(true);}}else{uint32_t blinkMs=apMode?500:250;if(now-lastWifiLedMs>=blinkMs){lastWifiLedMs=now;wifiLedState=!wifiLedState;setWifiLed(wifiLedState);}}
  if((importTargetPending||importDurationPending)&&now-configWaitStartedMs>=1500){if(importTargetPending)prefs.putInt("target",targetC);if(importDurationPending)prefs.putInt("duration",durationS);importTargetPending=false;importDurationPending=false;}
  if(settingsDirty&&now-settingsChangedMs>=2000){prefs.putInt("target",targetC);prefs.putInt("duration",durationS);settingsDirty=false;}
  updateBake();updateGuards();if(now-lastSampleMs>=10000){lastSampleMs=now;addSample();}
  static uint32_t lastBakeTick=0;const uint32_t bakeTick=((uint32_t)bakeState<<24)|bakeElapsedS;
  if(bakeTick!=lastBakeTick){lastBakeTick=bakeTick;controlDue=true;}
  // At least 200 ms between messages, so the Nano has finished replying (its serial port cannot send and receive at once).
  if((now-lastControlMs>=500||(controlDue&&nanoUp&&now-lastControlMs>=200))&&(!importTargetPending&&!importDurationPending)){
    lastControlMs=now;controlDue=false;
#if WAFFLE_DEBUG_TIMING
    static uint32_t sentTick=0;if(nanoUp&&bakeTick!=sentTick){sentTick=bakeTick;TIMING("tx-elapsed",bakeElapsedS);}
#endif
    if(!nanoUp){
      heaterOn=false;
      if(!nanoSessionStarted||now-lastHelloMs>=500)sendNanoHello();
    }else{
      nanoSessionStarted=true;
      if(settingsSyncPending)sendNanoSettings();else sendNanoState();
    }
  }
}

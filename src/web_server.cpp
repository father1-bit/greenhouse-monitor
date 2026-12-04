// web_server.cpp —— 手机网页端实现
#include "web_server.h"
#include "config.h"
#include "actuator.h"
#include "alert.h"
#include <WebServer.h>
#include <ArduinoJson.h>

static WebServer g_web(80);

// 数据快照（每轮 update 刷新，HTTP 请求时取用，避免在回调里反复读传感器）
static GreenhouseData g_snap;
static ControlStatus  g_ctrl;
static AlertState     g_alert;
static NetStatus      g_net;

// 命令处理：统一走 net_report 里注册的回调（与 MQTT 共用同一套动作）
static CommandHandler g_cmdHandler = nullptr;

// 告警文本（页面横幅用）
String alertText(const AlertState& a);

// ===== 页面 =====
// 每 2 秒轮询 /api/data，页面内渲染；告警在页面顶部横幅显示
static const char PAGE[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>智能大棚</title>
<style>
body{font-family:-apple-system,sans-serif;background:#0f1a12;color:#e8f5e9;margin:0;padding:16px}
h2{margin:0 0 12px;font-size:20px;color:#a5d6a7}
.grid{display:grid;grid-template-columns:1fr 1fr;gap:10px}
.card{background:#1b2e20;border-radius:12px;padding:14px}
.card .k{font-size:12px;color:#81c784;margin-bottom:6px}
.card .v{font-size:22px;font-weight:600}
.card .u{font-size:12px;color:#9e9e9e;margin-left:3px}
.banner{background:#b71c1c;color:#fff;padding:12px;border-radius:10px;margin-bottom:12px;display:none}
.ok{background:#1b5e20}
.btn{background:#37474f;color:#b0bec5;border:2px solid #546e7a;border-radius:12px;padding:16px 12px;font-size:16px;font-weight:600;width:100%;margin-top:8px;transition:all .2s;cursor:pointer}
.btn.on{background:#1b5e20;color:#c8e6c9;border-color:#4caf50;box-shadow:0 0 12px rgba(76,175,80,.5)}
.btn.mute{background:#4a1f1f;color:#ffcdd2;border-color:#c62828}
.btn.mute.muted{background:#1b5e20;color:#c8e6c9;border-color:#4caf50}
.btn:active{transform:scale(.97)}
.row{display:flex;gap:8px;margin-top:8px}
.row .btn{margin-top:0}
.foot{margin-top:14px;font-size:12px;color:#757575;line-height:1.7}
</style></head>
<body>
<h2>智能大棚</h2>
<div id="banner" class="banner"></div>
<div class="grid">
  <div class="card"><div class="k">空气温度</div><div><span id="t" class="v">--</span><span class="u">°C</span></div></div>
  <div class="card"><div class="k">空气湿度</div><div><span id="rh" class="v">--</span><span class="u">%</span></div></div>
  <div class="card"><div class="k">光照</div><div><span id="light" class="v">--</span><span class="u">%</span></div></div>
  <div class="card"><div class="k">烟雾</div><div><span id="smoke" class="v">--</span><span class="u">%</span></div></div>
  <div class="card"><div class="k">水位</div><div><span id="water" class="v">--</span><span class="u">%</span></div></div>
  <div class="card"><div class="k">TDS</div><div><span id="tds" class="v">--</span><span class="u">ppm</span></div></div>
  <div class="card"><div class="k">EC</div><div><span id="ec" class="v">--</span><span class="u">µS</span></div></div>
</div>
<div class="row">
  <button class="btn" id="pumpBtn" onclick="toggle('pump', pumpOn===true)">水泵</button>
</div>
<div class="row">
  <button class="btn" id="windBtn" onclick="toggle('wind', windOn===true)">风扇</button>
</div>
<div class="row">
  <button class="btn mute" id="muteBtn" onclick="toggleMute()">关闭警报</button>
</div>
<div class="foot" id="foot"></div>
<script>
var pumpOn=null, windOn=null;
function set(id,val,ok){
  var e=document.getElementById(id);
  e.innerText = (ok===false) ? '--' : (val===null||val===undefined) ? '--' : val;
}
function cmd(c){
  var x=new XMLHttpRequest();
  x.open('GET','/api/cmd?c='+c);x.send();
  setTimeout(refresh,150);
}
// 明确开关：发送 "pump on/off"、"wind on/off"，不再用切换语义。
// 切换语义在状态被外部命令打乱后会导致"点关闭反而开启"，必须改成显式指令。
// 发完立刻先"乐观刷新"按钮（不等设备回包），再在命令真正完成后拉一次真实状态，
// 这样点击手感是即时的，同时最终仍以设备回报为准。
function toggle(c, isOn){
  var cmd = c + ' ' + (isOn ? 'off' : 'on');
  var x=new XMLHttpRequest();
  x.onload=function(){ refresh(); };
  x.open('GET','/api/cmd?c='+encodeURIComponent(cmd));x.send();
  // 乐观更新：立刻把按钮翻到目标状态，避免等 500ms 轮询
  if(c==='pump'){ pumpOn=!isOn; paintBtn('pumpBtn', pumpOn, '水泵'); }
  else          { windOn=!isOn; paintBtn('windBtn', windOn, '风扇'); }
}
// 关闭警报：静音蜂鸣器与外网推送（告警状态本身仍继续检测并显示）
// 再点一次解除静音。静音状态不写 Flash，复位后自动恢复。
var mutedOn=false;
function toggleMute(){
  var cmd = mutedOn ? 'alert unmute' : 'alert mute';
  var x=new XMLHttpRequest();
  x.onload=function(){ refresh(); };
  x.open('GET','/api/cmd?c='+encodeURIComponent(cmd));x.send();
  mutedOn=!mutedOn;
  paintMute();
}
function paintMute(){
  var e=document.getElementById('muteBtn');
  e.className='btn mute'+(mutedOn?' muted':'');
  e.innerText = mutedOn ? '警报已静音（点击恢复）' : '关闭警报';
}
// 按真实状态刷新按钮：开=绿色高亮，关=灰色
function paintBtn(id,on,label){
  var e=document.getElementById(id);
  if(on===null){ e.className='btn'; e.innerText=label+' …'; return; }
  e.className='btn '+(on?'on':'');
  e.innerText=label+' '+(on?'开':'关');
}
function refresh(){
  var x=new XMLHttpRequest();
  x.onload=function(){
    var d=JSON.parse(x.responseText);
    set('t', d.t.toFixed(1), d.ok_air);
    set('rh', d.rh.toFixed(1), d.ok_air);
    set('light', d.light.toFixed(0), d.ok_light);
    set('smoke', d.smoke.toFixed(0), d.ok_smoke);
    set('water', d.water.toFixed(0), d.ok_water);
    set('tds', d.tds.toFixed(0), d.ok_ec);
    set('ec', d.ec.toFixed(0), d.ok_ec);

    pumpOn=!!d.pump; windOn=!!d.wind;
    paintBtn('pumpBtn', pumpOn, '水泵');
    paintBtn('windBtn', windOn, '风扇');

    mutedOn=!!d.muted;
    paintMute();

    var b=document.getElementById('banner');
    if(d.alert){ b.style.display='block'; b.innerText=d.alert; }
    else { b.style.display='none'; }

    document.getElementById('foot').innerText =
      'IP '+d.ip+'  信号 '+d.rssi+'dBm  MQTT '+(d.mqtt?'已连接':'未连接')+
      '\n模式 '+d.mode+(d.fault?'  [故障锁存]':'');
  };
  x.open('GET','/api/data');x.send();
}
setInterval(refresh,500); refresh();
</script></body></html>
)rawliteral";

static void handleRoot() {
    g_web.send_P(200, "text/html; charset=utf-8", PAGE);
}

// 传感器 + 状态 JSON（页面轮询这个）
static void handleData() {
    StaticJsonDocument<768> doc;
    doc["t"]   = isnan(g_snap.airTempC)    ? 0.0f : g_snap.airTempC;
    doc["rh"]  = isnan(g_snap.airHumidity) ? 0.0f : g_snap.airHumidity;
    doc["light"] = isnan(g_snap.lightPct)  ? 0.0f : g_snap.lightPct;
    doc["water"] = isnan(g_snap.waterPct) ? 0.0f : g_snap.waterPct;
    doc["ph"]  = isnan(g_snap.soilPh)      ? 0.0f : g_snap.soilPh;
    doc["tds"] = isnan(g_snap.soilTdsPpm)  ? 0.0f : g_snap.soilTdsPpm;
    doc["ec"]  = isnan(g_snap.soilEcUs)    ? 0.0f : g_snap.soilEcUs;
    doc["smoke"] = isnan(g_snap.smokePct) ? 0.0f : g_snap.smokePct;

    doc["ok_air"]   = g_snap.status[SENSOR_AIR]   == SENSOR_OK;
    doc["ok_light"] = g_snap.status[SENSOR_LIGHT] == SENSOR_OK;
    doc["ok_water"] = g_snap.status[SENSOR_WATER] == SENSOR_OK;
    doc["ok_ph"]    = g_snap.status[SENSOR_PH]    == SENSOR_OK;
    doc["ok_ec"]    = g_snap.status[SENSOR_EC]    == SENSOR_OK;
    doc["ok_smoke"] = g_snap.status[SENSOR_SMOKE] == SENSOR_OK;

    doc["pump"]  = actuator_is_on(ACT_PUMP);
    doc["vent"]  = actuator_is_on(ACT_VENT);   // 通风窗（舵机）
    doc["wind"]  = actuator_is_on(ACT_FAN);    // 风扇（继电器）
    doc["waterLow"] = g_snap.waterLow;
    doc["fault"] = (g_ctrl.mode == CTRL_FAULT);
    doc["mode"]  = (int)g_ctrl.mode;
    doc["ip"]    = g_net.ip;
    doc["rssi"]  = g_net.rssi;
    doc["mqtt"]  = g_net.mqttConnected;
    doc["alert"] = alertText(g_alert);
    doc["muted"] = alert_isMuted();

    String out;
    serializeJson(doc, out);
    g_web.send(200, "application/json; charset=utf-8", out);
}

// 控制命令：/api/cmd?c=pump 或 c=pump%20off（带参数时按空格拆成 cmd + arg）
static void handleCmd() {
    String c = g_web.arg("c");
    c.trim();

    String cmd = c, arg = "";
    int sp = c.indexOf(' ');
    if (sp > 0) {
        cmd = c.substring(0, sp);
        arg = c.substring(sp + 1);
        arg.trim();
    }

    // ⚠️ 去重：浏览器可能因缓存旧 JS、多标签页、后台保活等原因**重复提交同一命令**。
    //    表现是"没人操作，设备却每隔几十秒自己启动一次"。
    //    这里对完全相同的请求做 3 秒窗口去重，第二次及以后直接应答 ok 但不执行。
    static String lastReq = "";
    static uint32_t lastReqMs = 0;
    uint32_t now = millis();
    if (c == lastReq && (now - lastReqMs) < WEB_CMD_DEDUP_MS) {
        Serial.printf("[Web] 忽略重复命令（%lums 内重复）：%s\n",
                      (unsigned long)(now - lastReqMs), c.c_str());
        g_web.send(200, "application/json", "{\"ack\":\"dup\"}");
        return;
    }
    lastReq = c;
    lastReqMs = now;

    Serial.printf("[Web] /api/cmd c='%s' -> cmd='%s' arg='%s'\n",
                  c.c_str(), cmd.c_str(), arg.c_str());

    bool ok = g_cmdHandler ? g_cmdHandler(cmd.c_str(), arg.c_str()) : false;
    g_web.send(200, "application/json", ok ? "{\"ack\":\"ok\"}" : "{\"ack\":\"rejected\"}");
}

// 告警文本（页面横幅用）
String alertText(const AlertState& a) {
    if (a.controlFault) return "⚠️ 控制故障锁存，请检查设备";
    String s;
    if (a.tempHigh) s += "气温过高 ";
    if (a.smokeAlarm) s += "烟雾/可燃气体超标 ";
    if (a.tdsHigh) s += "TDS过高(水泵已禁止) ";
    if (a.lightLow) s += "光照过低(补光中) ";
    if (a.waterLow) s += "水位过低(水泵已禁止) ";
    return s;
}

// 统一命令入口由 main.cpp 的 execAction 提供，通过 net_setCommandHandler 注册
void web_setCommandHandler(CommandHandler handler) { g_cmdHandler = handler; }

void web_init() {
    if (!WEB_SERVER_ENABLED) {
        Serial.println("[Web] 网页服务已临时关闭（WEB_SERVER_ENABLED=false），用于排查命令来源");
        return;
    }
    g_web.on("/", handleRoot);
    g_web.on("/api/data", handleData);
    g_web.on("/api/cmd", handleCmd);
    g_web.begin(80);
    Serial.println("[Web] 手机页面已就绪，连接同一 WiFi 后访问 http://<板子IP>/");
}

void web_update(const GreenhouseData& d, const ControlStatus& ctrl,
                const AlertState& alert, const NetStatus& net) {
    if (!WEB_SERVER_ENABLED) return;
    g_snap  = d;
    g_ctrl  = ctrl;
    g_alert = alert;
    g_net   = net;
    g_web.handleClient();
}

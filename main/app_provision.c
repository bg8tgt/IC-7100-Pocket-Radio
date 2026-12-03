// app_provision.c - small SoftAP web form for first-time configuration.
#include "app_provision.h"

#include "app_config.h"
#include "app_state.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "icom_net.h"
#include "radio_app.h"
#include "radio_stations.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "app_provision";
static httpd_handle_t s_httpd;
static esp_netif_t *s_ap_netif;
static bool s_active;
#define FORM_BODY_MAX 1024
#define HTML_BUF_MAX 8192
#define SCAN_AP_MAX 12
static char s_form_body[FORM_BODY_MAX];
static char s_html[HTML_BUF_MAX];

// Minimal HTML attribute escaping so echoed config cannot break the form.
static void html_attr(const char *src, char *dst, size_t dst_len)
{
    size_t j = 0;
    if (dst_len == 0) return;
    for (size_t i = 0; src != NULL && src[i] != '\0' && j + 6 < dst_len; ++i) {
        switch (src[i]) {
            case '&': memcpy(dst + j, "&amp;", 5); j += 5; break;
            case '<': memcpy(dst + j, "&lt;", 4); j += 4; break;
            case '>': memcpy(dst + j, "&gt;", 4); j += 4; break;
            case '"': memcpy(dst + j, "&quot;", 6); j += 6; break;
            default: dst[j++] = src[i]; break;
        }
    }
    dst[j] = '\0';
}

// A single HTML response helper: explicit charset in both the HTTP header and
// a full <html><head><meta charset> structure. IE ignores a bare
// "<!doctype><meta charset>" without <head> and falls back to GBK, which is
// what produced mojibake on the success page.
static esp_err_t send_html(httpd_req_t *req, const char *body)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t send_text(httpd_req_t *req, const char *msg, int code)
{
    char status[32];
    snprintf(status, sizeof(status), "%d %s", code,
             code == 200 ? "OK" : (code == 500 ? "Internal Server Error" : "Bad Request"));
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_send(req, msg, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t send_message(httpd_req_t *req, const char *title, const char *msg, int code)
{
    char status[32];
    snprintf(status, sizeof(status), "%d %s", code,
             code == 400 ? "Bad Request" : (code == 500 ? "Internal Server Error" : "OK"));
    httpd_resp_set_status(req, status);
    const int n = snprintf(
        s_html, sizeof(s_html),
        "<!doctype html><html lang='zh-CN'><head><meta charset='utf-8'>"
        "<meta http-equiv='Content-Type' content='text/html; charset=utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>%s</title><style>body{font-family:sans-serif;background:#0b1220;"
        "color:#e8f1ff;margin:0;padding:24px}h1{font-size:22px}"
        "a{color:#38bdf8}</style></head><body>"
        "<h1>%s</h1><p>%s</p><p><a href='/'>返回配网页面</a></p>"
        "</body></html>",
        title, title, msg);
    if (n < 0 || n >= (int)sizeof(s_html)) return ESP_FAIL;
    return send_html(req, s_html);
}

// Buffer the urlencoded POST body once per request, then parse fields from it.
static esp_err_t read_form_body(httpd_req_t *req)
{
    s_form_body[0] = '\0';
    if (req->content_len <= 0 || req->content_len > FORM_BODY_MAX - 1) {
        return ESP_ERR_INVALID_SIZE;
    }
    const int got = httpd_req_recv(req, s_form_body, (size_t)req->content_len);
    if (got < 0) return ESP_FAIL;
    s_form_body[got] = '\0';
    return ESP_OK;
}

// application/x-www-form-urlencoded decoding. httpd_query_key_value() only
// copies raw bytes and does NOT decode them, so passwords/SSIDs containing a
// space ('+' on the wire) or %XX escapes were stored encoded and Wi-Fi auth
// failed. Decode '+' and %XX here so credentials round-trip exactly.
static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void url_decode(const char *src, size_t src_len, char *dst, size_t dst_len)
{
    size_t o = 0;
    for (size_t i = 0; i < src_len && o + 1 < dst_len; ++i) {
        if (src[i] == '+') {
            dst[o++] = ' ';
        } else if (src[i] == '%' && i + 2 < src_len) {
            const int hi = hex_nibble(src[i + 1]);
            const int lo = hex_nibble(src[i + 2]);
            if (hi >= 0 && lo >= 0) {
                dst[o++] = (char)((hi << 4) | lo);
                i += 2;
            } else {
                dst[o++] = src[i];
            }
        } else {
            dst[o++] = src[i];
        }
    }
    dst[o] = '\0';
}

static esp_err_t field_str(httpd_req_t *req, const char *name, char *dst, size_t len)
{
    (void)req;
    dst[0] = '\0';
    const size_t name_len = strlen(name);
    const char *pos = s_form_body;
    while (*pos != '\0') {
        const char *amp = strchr(pos, '&');
        const size_t pair_len = amp ? (size_t)(amp - pos) : strlen(pos);
        const char *eq = memchr(pos, '=', pair_len);
        if (eq != NULL && (size_t)(eq - pos) == name_len &&
            strncasecmp(pos, name, name_len) == 0) {
            const size_t val_len = pair_len - (size_t)(eq - pos) - 1;
            url_decode(eq + 1, val_len, dst, len);
            return ESP_OK;
        }
        if (amp == NULL) break;
        pos = amp + 1;
    }
    return ESP_OK; // Absent field -> empty string (caller keeps old value).
}

static uint32_t field_u32(httpd_req_t *req, const char *name, uint32_t fallback)
{
    char buf[32] = {0};
    if (field_str(req, name, buf, sizeof(buf)) != ESP_OK || buf[0] == '\0') return fallback;
    char *end = NULL;
    const unsigned long v = strtoul(buf, &end, 0);
    return end == buf ? fallback : (uint32_t)v;
}

// Model -> (CI-V address, baud) presets from icom_models.py.
typedef struct { const char *name; uint8_t addr; uint32_t baud; } model_t;
static const model_t MODELS[] = {
    {"IC-7100", 0x88, 19200}, {"IC-705", 0xA4, 115200},
    {"IC-7300", 0x94, 115200}, {"IC-7610", 0x98, 115200},
    {"IC-9700", 0xA2, 115200}, {"IC-9100", 0x7C, 19200},
};
#define MODEL_COUNT (sizeof(MODELS) / sizeof(MODELS[0]))

static esp_err_t root_handler(httpd_req_t *req)
{
    app_config_t cfg;
    app_config_get(&cfg);
    char ssid[APP_CONFIG_WIFI_SSID_MAX * 6];
    char host[APP_CONFIG_HOST_MAX * 6];
    html_attr(cfg.wifi_ssid, ssid, sizeof(ssid));
    html_attr(cfg.radio_host, host, sizeof(host));

    char options[512] = {0};
    size_t pos = 0;
    for (size_t i = 0; i < MODEL_COUNT; ++i) {
        const bool selected = (cfg.civ_addr == MODELS[i].addr);
        int n = snprintf(options + pos, sizeof(options) - pos,
                         "<option value='%u'%s>%s</option>",
                         (unsigned)i, selected ? " selected" : "", MODELS[i].name);
        if (n <= 0 || (size_t)n >= sizeof(options) - pos) break;
        pos += (size_t)n;
    }

    // Passwords are intentionally NOT echoed back to the page.
    const int written = snprintf(
        s_html, sizeof(s_html),
        "<!doctype html><html lang='zh-CN'><head><meta charset='utf-8'>"
        "<meta http-equiv='Content-Type' content='text/html; charset=utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>ICOM 7100 配网</title>"
        "<style>body{font-family:sans-serif;background:#0b1220;color:#e8f1ff;margin:0;padding:18px}"
        "h1{font-size:20px}label{display:block;margin:10px 0 4px}"
        "input,select{width:100%%;max-width:360px;padding:8px;border-radius:6px;"
        "border:1px solid #334155;background:#111827;color:#e8f1ff}"
        "button{margin-top:16px;padding:10px 18px;border:0;border-radius:6px;"
        "background:#2563eb;color:white}p{color:#93c5fd}"
        ".sec{margin-top:18px;border-top:1px solid #334155;padding-top:8px;color:#38bdf8}"
        "#apList button{display:block;width:100%%;max-width:360px;margin:4px 0;"
        "background:#1e3a8a;text-align:left}"
        "</style>"
        "<script>"
        "var PRESETS=[[0x88,19200],[0xA4,115200],[0x94,115200],[0x98,115200],[0xA2,115200],[0x7C,19200]];"
        "function applyModel(){var s=document.getElementById('model');"
        "var p=PRESETS[parseInt(s.value,10)];if(!p)return;"
        "var h=('0'+p[0].toString(16)).slice(-2).toUpperCase();"
        "document.getElementById('addr').value=h;"
        "document.getElementById('baud').value=String(p[1]);}"
        "function pick(el){document.getElementById('ssid').value=el.getAttribute('data-ssid');"
        "var out=document.getElementById('apList');while(out.firstChild)out.removeChild(out.firstChild);"
        "out.appendChild(document.createTextNode('已选择: '+el.getAttribute('data-ssid')));}"
        "function scanWifi(){var btn=document.getElementById('scanBtn');btn.disabled=true;"
        "var out=document.getElementById('apList');while(out.firstChild)out.removeChild(out.firstChild);"
        "out.appendChild(document.createTextNode('扫描中，请稍候...'));"
        "var x=new XMLHttpRequest();x.open('GET','/scan',true);"
        "x.onreadystatechange=function(){if(x.readyState!==4)return;btn.disabled=false;"
        "while(out.firstChild)out.removeChild(out.firstChild);"
        "if(x.status!==200){out.appendChild(document.createTextNode('扫描失败，请重试'));return;}"
        "var d;try{d=JSON.parse(x.responseText);}catch(e){"
        "out.appendChild(document.createTextNode('扫描结果解析失败'));return;}"
        "if(!d.aps||d.aps.length===0){out.appendChild(document.createTextNode('没有发现 Wi-Fi 网络'));return;}"
        "for(var i=0;i<d.aps.length;i++){var ap=d.aps[i];var b=document.createElement('button');"
        "b.type='button';b.setAttribute('data-ssid',ap.ssid);"
        "b.textContent=ap.ssid+'  '+ap.rssi+' dBm  CH'+ap.chan+'  '+(ap.auth?'加密':'开放');"
        "b.onclick=function(){pick(this);};out.appendChild(b);}};x.send();}"
        "</script></head><body>"
        "<h1>ICOM 7100 随身控制台</h1>"
        "<p>当前配置已填入。修改后保存即重新连接；密码留空表示不修改。</p>"
        "<form action='/save' method='post'>"
        "<div class='sec'>Wi-Fi</div>"
        "<label>Wi-Fi 名称 (SSID)</label><input id='ssid' name='ssid' maxlength='31' value='%s'>"
        "<label>Wi-Fi 密码 (留空=不修改)</label><input name='wpass' type='password' maxlength='63'>"
        "<div class='sec'>扫描附近 Wi-Fi</div>"
        "<button type='button' id='scanBtn' onclick='scanWifi()'>扫描并添加网络</button>"
        "<div id='apList'></div>"
        "<div class='sec'>电台网络透传 (TCP 串口服务器)</div>"
        "<label>电台型号</label><select name='model' onchange='applyModel()'>%s</select>"
        "<label>电台 IP 地址</label><input name='host' maxlength='63' value='%s' placeholder='192.168.1.100'>"
        "<label>端口 (默认 4001)</label><input name='port' maxlength='5' value='%u'>"
        "<label>波特率 (串口服务器侧，默认 19200)</label><input id='baud' name='baud' maxlength='6' value='%u'>"
        "<label>地址码 (16进制, IC-7100=88)</label><input id='addr' name='addr' maxlength='2' value='%02X'>"
        "<div class='sec'>频道与控制</div>"
        "<label>A 频道频率 (Hz)</label><input name='cha' value='%lu'>"
        "<label>A 频道模式 (00-17)</label><input name='ma' value='%02x'>"
        "<label>B 频道频率 (Hz)</label><input name='chb' value='%lu'>"
        "<label>B 频道模式 (00-17)</label><input name='mb' value='%02x'>"
        "<label>调谐步进 (Hz)</label><input name='step' value='%lu'>"
        "<label>发射功率 %%</label><input name='power' value='%u'>"
        "<label>接收音量 %%</label><input name='vol' value='%u'>"
        "<label>降噪 NR</label><select name='nr'><option value='0'%s>关</option>"
        "<option value='1'%s>开</option></select>"
        "<label>下键功能 (0模式 1提示音 2重连 3静音 4无)</label><input name='sk' value='%u'>"
        "<label style='display:flex;align-items:center;gap:8px'>"
        "<input type='checkbox' name='autorc' value='1' style='width:auto' checked> 保存后自动重连电台</label>"
        "<button type='submit'>保存</button></form>"
        "<div class='sec'>连接控制</div>"
        "<button type='button' id='apOnBtn' onclick='doAction(\"ap_on\")'>打开热点(手机配网)</button>"
        "<button type='button' onclick='doAction(\"ap_off\")'>关闭热点</button>"
        "<button type='button' onclick='doAction(\"reconnect\")'>重连电台</button>"
        "<button type='button' onclick='doAction(\"cancel\")'>取消自动重连</button>"
        "<p><a href='/manage'>电台列表与管理（增删 / 改名 / 同步控制）</a></p>"
        "<p id='actMsg'></p>"
        "<script>"
        "function doAction(a){var m=document.getElementById('actMsg');m.textContent='执行中...';"
        "var x=new XMLHttpRequest();x.open('POST','/action',true);"
        "x.setRequestHeader('Content-Type','application/x-www-form-urlencoded');"
        "x.onreadystatechange=function(){if(x.readyState!==4)return;"
        "m.textContent=(x.status===200?x.responseText:('操作失败 '+x.status));};"
        "x.send('act='+encodeURIComponent(a));}"
        "</script></body></html>",
        ssid, options, host, (unsigned)cfg.radio_port, (unsigned)cfg.radio_baud,
        (unsigned)cfg.civ_addr,
        (unsigned long)cfg.ch_a_hz, (unsigned)cfg.ch_a_mode,
        (unsigned long)cfg.ch_b_hz, (unsigned)cfg.ch_b_mode,
        (unsigned long)cfg.step_hz, (unsigned)cfg.tx_power,
        (unsigned)cfg.volume,
        cfg.nr_on ? "" : " checked", cfg.nr_on ? " checked" : "",
        (unsigned)cfg.side_ok);
    if (written < 0 || written >= (int)sizeof(s_html)) {
        return send_message(req, "页面过大", "配置内容超出缓冲区", 500);
    }
    return send_html(req, s_html);
}

// Append a JSON string literal. SSIDs are raw byte arrays and may occupy all
// 32 bytes without a terminator, so the length is explicit.
static size_t json_append_string(char *dst, size_t cap, size_t pos,
                                 const uint8_t *src, size_t len)
{
    if (pos >= cap) return pos;
    dst[pos++] = '"';
    for (size_t i = 0; i < len && src[i] != '\0'; ++i) {
        const uint8_t c = src[i];
        if (c == '"' || c == '\\') {
            if (pos + 2 >= cap) break;
            dst[pos++] = '\\';
            dst[pos++] = (char)c;
        } else if (c < 0x20) {
            if (pos + 6 >= cap) break;
            pos += (size_t)snprintf(dst + pos, cap - pos, "\\u%04x", (unsigned)c);
        } else {
            if (pos + 1 >= cap) break;
            dst[pos++] = (char)c;
        }
    }
    if (pos < cap) dst[pos++] = '"';
    if (pos < cap) dst[pos] = '\0';
    return pos;
}

// GET /scan returns the strongest nearby APs as JSON. The page's JavaScript
// fills the SSID field with the selected entry. Scanning runs in APSTA mode so
// the SoftAP configuration page stays reachable while the scan is in progress.
static esp_err_t scan_handler(httpd_req_t *req)
{
    wifi_scan_config_t scan_cfg = {0};
    scan_cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    esp_err_t err = esp_wifi_scan_start(&scan_cfg, true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi 扫描失败: %s", esp_err_to_name(err));
        return send_message(req, "扫描失败", "Wi-Fi 扫描失败，请重试", 500);
    }

    uint16_t ap_count = 0;
    err = esp_wifi_scan_get_ap_num(&ap_count);
    if (err != ESP_OK) return send_message(req, "扫描失败", "读取扫描结果失败", 500);
    if (ap_count > SCAN_AP_MAX) ap_count = SCAN_AP_MAX;

    wifi_ap_record_t *aps = NULL;
    if (ap_count > 0) {
        aps = calloc(ap_count, sizeof(*aps));
        if (aps == NULL) return send_message(req, "扫描失败", "内存不足", 500);
        uint16_t got = ap_count;
        err = esp_wifi_scan_get_ap_records(&got, aps);
        if (err != ESP_OK) {
            free(aps);
            return send_message(req, "扫描失败", "读取扫描结果失败", 500);
        }
        ap_count = got;
        // Strongest first: a short list is more useful than alphabetical order.
        for (uint16_t i = 1; i < ap_count; ++i) {
            const wifi_ap_record_t item = aps[i];
            int16_t j = (int16_t)i - 1;
            while (j >= 0 && aps[j].rssi < item.rssi) {
                aps[j + 1] = aps[j];
                --j;
            }
            aps[j + 1] = item;
        }
    }

    size_t pos = 0;
    int n = snprintf(s_html, sizeof(s_html), "{\"aps\":[");
    if (n < 0) { free(aps); return send_message(req, "扫描失败", "结果过大", 500); }
    pos = (size_t)n;
    size_t written = 0;
    for (uint16_t i = 0; i < ap_count; ++i) {
        if (pos + 192 >= sizeof(s_html)) break;
        pos += (size_t)snprintf(s_html + pos, sizeof(s_html) - pos,
                                "%s{\"ssid\":", written ? "," : "");
        pos = json_append_string(s_html, sizeof(s_html), pos,
                                 aps[i].ssid, sizeof(aps[i].ssid));
        if (pos >= sizeof(s_html)) break;
        n = snprintf(s_html + pos, sizeof(s_html) - pos,
                     ",\"rssi\":%d,\"auth\":%u,\"chan\":%u}",
                     (int)aps[i].rssi, (unsigned)aps[i].authmode,
                     (unsigned)aps[i].primary);
        if (n < 0 || (size_t)n >= sizeof(s_html) - pos) break;
        pos += (size_t)n;
        ++written;
    }
    free(aps);
    n = snprintf(s_html + pos, sizeof(s_html) - pos, "]}");
    if (n < 0 || (size_t)n >= sizeof(s_html) - pos) {
        return send_message(req, "扫描失败", "结果过大", 500);
    }
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    return httpd_resp_send(req, s_html, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t save_handler(httpd_req_t *req)
{
    const esp_err_t body_err = read_form_body(req);
    if (body_err != ESP_OK) return send_message(req, "请求错误", "表单内容过大或无法读取", 400);

    app_config_t old;
    app_config_get(&old);

    char ssid[APP_CONFIG_WIFI_SSID_MAX] = {0};
    char wpass[APP_CONFIG_WIFI_PASS_MAX] = {0};
    char host[APP_CONFIG_HOST_MAX] = {0};
    if (field_str(req, "ssid", ssid, sizeof(ssid)) != ESP_OK ||
        field_str(req, "wpass", wpass, sizeof(wpass)) != ESP_OK ||
        field_str(req, "host", host, sizeof(host)) != ESP_OK) {
        return send_message(req, "请求错误", "表单字段缺失", 400);
    }
    if (wpass[0] == '\0') snprintf(wpass, sizeof(wpass), "%s", old.wifi_pass);

    if (ssid[0] == '\0' || host[0] == '\0') {
        return send_message(req, "参数不完整", "SSID 和电台 IP 地址不能为空", 400);
    }

    uint32_t port = field_u32(req, "port", old.radio_port ? old.radio_port : ICOM_PASSTHROUGH_PORT);
    if (port == 0 || port > 65535U) port = ICOM_PASSTHROUGH_PORT;
    uint32_t baud = field_u32(req, "baud", old.radio_baud ? old.radio_baud : 19200U);
    if (baud > 1000000U) baud = 19200U;

    // Model selection updates address/baud unless overridden below.
    const uint32_t model_idx = field_u32(req, "model", 0xFFFFFFFFU);
    uint8_t addr = (uint8_t)field_u32(req, "addr", old.civ_addr ? old.civ_addr : ICOM_CIV_ADDR_7100);
    if (model_idx < MODEL_COUNT) {
        addr = MODELS[model_idx].addr;
        baud = MODELS[model_idx].baud;
    }
    if (addr == 0) addr = ICOM_CIV_ADDR_7100;

    const uint32_t cha = field_u32(req, "cha", old.ch_a_hz);
    const uint32_t chb = field_u32(req, "chb", old.ch_b_hz);
    const uint8_t ma = (uint8_t)field_u32(req, "ma", old.ch_a_mode);
    const uint8_t mb = (uint8_t)field_u32(req, "mb", old.ch_b_mode);
    uint32_t step = field_u32(req, "step", old.step_hz);
    if (step == 0) step = 10000U;
    uint8_t power = (uint8_t)field_u32(req, "power", old.tx_power);
    if (power > 100) power = 100;
    uint8_t vol = (uint8_t)field_u32(req, "vol", old.volume);
    if (vol > 100) vol = 100;
    const bool nr = field_u32(req, "nr", old.nr_on ? 1U : 0U) != 0;
    uint8_t su = (uint8_t)field_u32(req, "su", old.side_up);
    uint8_t sk = (uint8_t)field_u32(req, "sk", old.side_ok);
    if (su >= APP_SIDE_COUNT) su = APP_SIDE_NONE;
    if (sk >= APP_SIDE_COUNT) sk = APP_SIDE_NONE;

    esp_err_t err = app_config_save_wifi(ssid, wpass);
    if (err == ESP_OK) err = app_config_save_radio(host, "", "", (uint16_t)port);
    if (err == ESP_OK) err = app_config_save_transport((uint16_t)port, addr, (uint16_t)baud);
    if (err == ESP_OK) err = app_config_save_channel('A', cha, ma);
    if (err == ESP_OK) err = app_config_save_channel('B', chb, mb);
    if (err == ESP_OK) err = app_config_save_step(step);
    if (err == ESP_OK) err = app_config_save_power(power);
    if (err == ESP_OK) err = app_config_save_volume(vol);
    if (err == ESP_OK) err = app_config_save_nr(nr);
    if (err == ESP_OK) err = app_config_save_side_keys((app_side_action_t)su,
                                                       (app_side_action_t)sk);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "保存配置失败: %s", esp_err_to_name(err));
        return send_message(req, "保存失败", "配置写入失败，请重试", 500);
    }

    // "Auto reconnect after save" is optional; the user can cancel it on the
    // page. When unchecked, keep settings but do not disturb the radio link.
    const bool auto_reconnect = field_u32(req, "autorc", 1U) != 0;
    if (auto_reconnect) {
        send_message(req, "保存成功", "正在连接电台，可以关闭此页面。", 200);
        icom_net_request_reconnect();
    } else {
        send_message(req, "保存成功", "配置已保存，未重新连接电台。", 200);
        icom_net_cancel_reconnect();
    }
    return ESP_OK;
}

// POST /action — connection controls from the phone page:
//   act=ap_on       open the SoftAP for phone provisioning
//   act=ap_off      close the SoftAP and resume the STA/radio link
//   act=reconnect   reconnect the radio now
//   act=cancel      pause automatic reconnect retries
static esp_err_t action_handler(httpd_req_t *req)
{
    const esp_err_t body_err = read_form_body(req);
    if (body_err != ESP_OK) {
        return send_message(req, "请求错误", "表单内容过大或无法读取", 400);
    }
    char act[24] = {0};
    field_str(req, "act", act, sizeof(act));

    const char *message;
    enum { ACT_NONE, ACT_AP_ON, ACT_AP_OFF, ACT_RECONNECT, ACT_CANCEL } action = ACT_NONE;
    if (strcmp(act, "ap_on") == 0) {
        action = ACT_AP_ON;
        message = "热点已开启，手机连接 AI-Passport-ICOM 后访问 192.168.4.1 配网。";
    } else if (strcmp(act, "ap_off") == 0) {
        action = ACT_AP_OFF;
        message = "热点已关闭，正在恢复电台连接。";
    } else if (strcmp(act, "reconnect") == 0) {
        action = ACT_RECONNECT;
        message = "正在重新连接电台。";
    } else if (strcmp(act, "cancel") == 0) {
        action = ACT_CANCEL;
        message = "已取消自动重连，配置已保留。";
    } else {
        return send_message(req, "请求错误", "未知操作", 400);
    }

    // Send the response first: ap_off will tear down the SoftAP the phone is
    // using, so the browser must receive the confirmation before the disconnect.
    esp_err_t err = send_message(req, "操作成功", message, 200);
    switch (action) {
        case ACT_AP_ON:      icom_net_start_provisioning(); break;
        case ACT_AP_OFF:     icom_net_stop_provisioning(); break;
        case ACT_RECONNECT:  icom_net_request_reconnect(); break;
        case ACT_CANCEL:     icom_net_cancel_reconnect(); break;
        default: break;
    }
    return err;
}

// ---------------------------------------------------------------------------
// Station management + panel sync. All output is streamed in small chunks so
// the 130-entry list never needs a big RAM buffer on this no-PSRAM device.
// ---------------------------------------------------------------------------
static esp_err_t json_printf(httpd_req_t *req, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof(buf)) return ESP_ERR_INVALID_SIZE;
    return httpd_resp_send_chunk(req, buf, (size_t)n);
}

static size_t json_append_str(char *dst, size_t cap, size_t pos, const char *src)
{
    if (pos >= cap) return pos;
    dst[pos++] = '"';
    for (size_t i = 0; src != NULL && src[i] != '\0' && pos + 6 < cap; ++i) {
        const unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') {
            dst[pos++] = '\\';
            dst[pos++] = (char)c;
        } else if (c < 0x20) {
            pos += (size_t)snprintf(dst + pos, cap - pos, "\\u%04x", (unsigned)c);
        } else {
            dst[pos++] = (char)c;
        }
    }
    if (pos < cap) dst[pos++] = '"';
    return pos;
}

static void append_station_json(char *buf, size_t cap, const radio_station_view_t *v,
                                bool comma)
{
    size_t p = 0;
    p += (size_t)snprintf(buf, cap, "%s{\"k\":%u,\"c\":%u,\"t\":%u,\"n\":",
                          comma ? "," : "", (unsigned)v->key,
                          v->builtin ? 1U : 0U, (unsigned)v->tier);
    p = json_append_str(buf, cap, p, v->name);
    p += (size_t)snprintf(buf + p, cap - p, ",\"g\":");
    p = json_append_str(buf, cap, p, v->group);
    p += (size_t)snprintf(buf + p, cap - p, ",\"u\":");
    p = json_append_str(buf, cap, p, v->url);
    (void)snprintf(buf + p, cap - p, "}");
}

// GET /stations — full editable list (playable + hidden factory entries).
static esp_err_t stations_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    esp_err_t err = json_printf(req, "{\"stations\":[");
    if (err != ESP_OK) return err;
    char buf[512];
    for (uint16_t i = 0; i < radio_stations_count() && err == ESP_OK; ++i) {
        radio_station_view_t v;
        if (radio_stations_get(i, &v)) {
            append_station_json(buf, sizeof(buf), &v, i != 0);
            err = httpd_resp_send_chunk(req, buf, strlen(buf));
        }
    }
    if (err != ESP_OK) return err;
    err = json_printf(req, "],\"hidden\":[");
    if (err != ESP_OK) return err;
    for (uint16_t i = 0; i < radio_stations_hidden_count() && err == ESP_OK; ++i) {
        radio_station_view_t v;
        if (radio_stations_get_hidden(i, &v)) {
            append_station_json(buf, sizeof(buf), &v, i != 0);
            err = httpd_resp_send_chunk(req, buf, strlen(buf));
        }
    }
    if (err != ESP_OK) return err;
    (void)json_printf(req, "],\"count\":%u}",
                      (unsigned)radio_stations_count());
    return httpd_resp_send_chunk(req, NULL, 0);
}

// GET /status — the exact state shown on the device panel.
static esp_err_t status_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    radio_status_t st;
    radio_app_get_status(&st);
    radio_station_view_t view;
    uint16_t key = 0;
    if (radio_stations_get(st.index, &view)) key = view.key;
    static const char *state_names[] = {"空闲", "连接中", "播放中", "播放失败"};
    const char *state = st.state < 4 ? state_names[st.state] : "未知";

    char buf[512];
    size_t p = 0;
    p += (size_t)snprintf(buf, sizeof(buf),
                          "{\"mode\":%u,\"state\":\"%s\",\"paused\":%u,\"idx\":%u,"
                          "\"key\":%u,\"vol\":%u,\"count\":%u,\"played\":%lu,\"n\":",
                          radio_app_is_receiver() ? 1U : 0U, state,
                          st.paused ? 1U : 0U, (unsigned)st.index, (unsigned)key,
                          (unsigned)radio_app_get_volume(),
                          (unsigned)radio_stations_count(),
                          (unsigned long)st.played_ms);
    p = json_append_str(buf, sizeof(buf), p, st.name ? st.name : "");
    p += (size_t)snprintf(buf + p, sizeof(buf) - p, ",\"g\":");
    p = json_append_str(buf, sizeof(buf), p, st.group ? st.group : "");
    (void)snprintf(buf + p, sizeof(buf) - p, "}");
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    return httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
}

// POST /station — act=add|edit|del|restore, k = stable station key.
static esp_err_t station_handler(httpd_req_t *req)
{
    const esp_err_t body_err = read_form_body(req);
    if (body_err != ESP_OK) return send_text(req, "请求内容过大", 400);
    char act[16] = {0};
    char name[RADIO_ST_NAME_MAX] = {0};
    char url[RADIO_ST_URL_MAX] = {0};
    char group[RADIO_ST_GROUP_MAX] = {0};
    field_str(req, "act", act, sizeof(act));
    field_str(req, "n", name, sizeof(name));
    field_str(req, "u", url, sizeof(url));
    field_str(req, "g", group, sizeof(group));
    const uint32_t raw_key = field_u32(req, "k", 0xFFFFFFFFU);
    const uint8_t tier = (uint8_t)field_u32(req, "t", 4U);
    esp_err_t err;

    if (strcmp(act, "add") == 0) {
        err = radio_stations_add(name, url, group, tier);
    } else if (raw_key <= 0xFFFFU && strcmp(act, "edit") == 0) {
        err = radio_stations_update((uint16_t)raw_key, name, url, group, tier);
    } else if (raw_key <= 0xFFFFU && strcmp(act, "del") == 0) {
        err = radio_stations_remove((uint16_t)raw_key);
    } else if (raw_key <= 0xFFFFU && strcmp(act, "restore") == 0) {
        err = radio_stations_restore((uint16_t)raw_key);
    } else {
        return send_text(req, "未知操作或台号无效", 400);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "电台编辑失败 %s: %s", act, esp_err_to_name(err));
        return send_text(req, "保存失败：NVS 空间不足或台号无效", 500);
    }
    return send_text(req, "已保存", 200);
}

// POST /control — same operations as the three physical keys.
static esp_err_t control_handler(httpd_req_t *req)
{
    const esp_err_t body_err = read_form_body(req);
    if (body_err != ESP_OK) return send_text(req, "请求内容过大", 400);
    char act[16] = {0};
    field_str(req, "act", act, sizeof(act));
    const uint32_t raw_key = field_u32(req, "k", 0xFFFFFFFFU);
    const uint32_t val = field_u32(req, "v", 0U);
    uint16_t index = 0;
    esp_err_t err = ESP_OK;

    if (strcmp(act, "vol") == 0) {
        err = radio_app_set_volume((uint8_t)(val > 100U ? 100U : val));
    } else if (strcmp(act, "mode") == 0) {
        err = radio_app_set_mode(val ? RADIO_APP_MODE_RECEIVER
                                     : RADIO_APP_MODE_CONSOLE);
    } else if (strcmp(act, "pause") == 0 || strcmp(act, "prev") == 0 ||
               strcmp(act, "next") == 0) {
        if (!radio_app_is_receiver()) {
            err = radio_app_set_mode(RADIO_APP_MODE_RECEIVER);
        }
        if (err == ESP_OK) {
            if (strcmp(act, "pause") == 0) err = radio_app_toggle_play_pause();
            else err = radio_app_play_next(strcmp(act, "next") == 0 ? 1 : -1);
        }
    } else if (strcmp(act, "play") == 0 || strcmp(act, "select") == 0) {
        if (raw_key > 0xFFFFU || !radio_stations_find_key((uint16_t)raw_key, &index)) {
            return send_text(req, "电台不存在，请刷新列表", 400);
        }
        if (strcmp(act, "play") == 0 && !radio_app_is_receiver()) {
            err = radio_app_set_mode(RADIO_APP_MODE_RECEIVER);
        }
        if (err == ESP_OK) {
            err = strcmp(act, "play") == 0 ? radio_app_play(index)
                                           : radio_app_select_station(index);
        }
    } else {
        return send_text(req, "未知操作", 400);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "面板同步控制失败 %s: %s", act, esp_err_to_name(err));
        return send_text(req, "操作失败，请稍后重试", 500);
    }
    return send_text(req, "已执行", 200);
}

static const char MANAGE_HTML[] =
    "<!doctype html><html lang='zh-CN'><head><meta charset='utf-8'>"
    "<meta http-equiv='Content-Type' content='text/html; charset=utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>收音机列表与管理</title><style>"
    "body{font-family:sans-serif;background:#0b1220;color:#e8f1ff;margin:0;padding:16px}"
    "h1{font-size:20px}h2{font-size:16px;color:#38bdf8}"
    "button{margin:3px;padding:7px 11px;border:0;border-radius:6px;background:#2563eb;color:#fff}"
    "button.d{background:#b91c1c}button.g{background:#166534}"
    "input,select{padding:7px;margin:3px 0;border-radius:6px;border:1px solid #334155;"
    "background:#111827;color:#e8f1ff;max-width:100%;box-sizing:border-box}"
    ".row{display:flex;flex-wrap:wrap;gap:4px;align-items:center}"
    ".st{padding:8px 0;border-bottom:1px solid #334155}"
    ".cur{background:#132a45}input.f{display:block;width:100%}"
    "a{color:#38bdf8}#msg{color:#fcd34d;min-height:20px}"
    "</style><script src='/manage.js' defer></script></head><body>"
    "<h1>收音机列表与管理</h1><p><a href='/'>返回配网设置</a></p>"
    "<div id='ctl'></div><p id='msg'></p><h2>添加 / 修改电台</h2><div id='form'></div>"
    "<h2>电台列表</h2><div id='list'>加载中…</div>"
    "<h2>已隐藏的内置台</h2><div id='hidden'></div></body></html>";

static const char MANAGE_JS[] =
    "var editKey=0,curKey=0;"
    "function byId(i){return document.getElementById(i);}"
    "function esc(s){return String(s).replace(/&/g,'&amp;').replace(/</g,'&lt;')"
    ".replace(/>/g,'&gt;').replace(/\"/g,'&quot;');}"
    "function note(t){byId('msg').textContent=t;}"
    "function post(url,data,cb){var x=new XMLHttpRequest();x.open('POST',url,true);"
    "x.setRequestHeader('Content-Type','application/x-www-form-urlencoded');"
    "x.onreadystatechange=function(){if(x.readyState!==4)return;"
    "note(x.responseText||'已完成');if(cb)cb();};x.send(data);}"
    "function renderCtl(){byId('ctl').innerHTML="
    "`<div class=row><button data-act=play>播放当前</button>"
    "<button data-act=pause>播放/暂停</button><button data-act=prev>上一台</button>"
    "<button data-act=next>下一台</button><button data-act=console>回控制台</button>"
    "</div><div class=row><label>音量 <input id=vol type=range min=0 max=100></label>"
    "<span id=state></span></div>`;"
    "var bs=byId('ctl').querySelectorAll('button');"
    "for(var i=0;i<bs.length;i++){bs[i].onclick=function(){"
    "var a=this.getAttribute('data-act'),d;"
    "if(a==='console')d='act=mode&v=0';"
    "else if(a==='play'&&curKey)d='act=play&k='+curKey;"
    "else d='act='+a;"
    "post('/control',d,refresh);};}"
    "byId('vol').onchange=function(){post('/control','act=vol&v='+this.value,refresh);};}"
    "function renderForm(){byId('form').innerHTML="
    "`<input id=fn class=f placeholder='台名，例如：北京音乐广播'>"
    "<input id=fu class=f placeholder='流地址 http://...'>"
    "<input id=fg class=f placeholder='分组，例如：省台'>"
    "<input id=ft class=f type=number min=0 max=4 value=4 placeholder='分组序号0-4'>"
    "<div class=row><button id=fadd>添加</button><button id=fedit>保存到当前编辑台</button>"
    "<button id=fclear>清空</button></div>`;"
    "byId('fadd').onclick=function(){post('/station','act=add&n='+encodeURIComponent(byId('fn').value)"
    "+'&u='+encodeURIComponent(byId('fu').value)+'&g='+encodeURIComponent(byId('fg').value)"
    "+'&t='+encodeURIComponent(byId('ft').value),loadAll);};"
    "byId('fedit').onclick=function(){if(!editKey){note('请先点列表中某台的“改”');return;}"
    "post('/station','act=edit&k='+editKey+'&n='+encodeURIComponent(byId('fn').value)"
    "+'&u='+encodeURIComponent(byId('fu').value)+'&g='+encodeURIComponent(byId('fg').value)"
    "+'&t='+encodeURIComponent(byId('ft').value),loadAll);};"
    "byId('fclear').onclick=function(){editKey=0;byId('fn').value='';byId('fu').value='';"
    "byId('fg').value='';byId('ft').value=4;};}"
    "function edit(v){editKey=v.k;byId('fn').value=v.n;byId('fu').value=v.u;"
    "byId('fg').value=v.g;byId('ft').value=v.t;note('正在修改：'+v.n);}"
    "function rowHtml(v,hidden){var acts=hidden?'<button class=g data-o=restore>恢复</button>':"
    "'<button data-o=edit>改</button><button class=d data-o=del>删</button>';"
    "return `<div class=st data-k=${v.k}><b>${esc(v.n)}</b> <small>[${esc(v.g)}]</small>"
    "<br><small>${esc(v.u)}</small><div class=row><button data-o=play>听</button>"
    "<button data-o=sel>选中</button>${acts}</div></div>`;} "
    "function wire(id,hidden){var box=byId(id),rs=box.querySelectorAll('.st');"
    "for(var i=0;i<rs.length;i++){rs[i].querySelectorAll('button').forEach(function(b){"
    "b.onclick=function(){var k=this.parentNode.parentNode.getAttribute('data-k');"
    "var o=this.getAttribute('data-o');"
    "if(o==='play'||o==='sel')post('/control','act='+(o==='play'?'play':'select')+'&k='+k,refresh);"
    "else if(o==='edit'){var d=null;"
    "fetch('/stations').then(function(r){return r.json();}).then(function(j){"
    "j.stations.forEach(function(v){if(String(v.k)===String(k))d=v;});if(d)edit(d);});}"
    "else if(o==='del'){if(confirm('确定删除这个电台？'))post('/station','act=del&k='+k,loadAll);}"
    "else if(o==='restore')post('/station','act=restore&k='+k,loadAll);};});}}"
    "function loadAll(){var x=new XMLHttpRequest();x.open('GET','/stations',true);"
    "x.onreadystatechange=function(){if(x.readyState!==4||x.status!==200)return;"
    "var d=JSON.parse(x.responseText),h='',i;"
    "for(i=0;i<d.stations.length;i++)h+=rowHtml(d.stations[i],false);"
    "byId('list').innerHTML=h||'暂无电台';h='';"
    "for(i=0;i<d.hidden.length;i++)h+=rowHtml(d.hidden[i],true);"
    "byId('hidden').innerHTML=h||'无';wire('list',false);wire('hidden',true);};x.send();}"
    "function refresh(){var x=new XMLHttpRequest();x.open('GET','/status',true);"
    "x.onreadystatechange=function(){if(x.readyState!==4||x.status!==200)return;"
    "var d=JSON.parse(x.responseText);curKey=d.key;"
    "if(byId('vol'))byId('vol').value=d.vol;"
    "if(byId('state'))byId('state').textContent=(d.mode?'收音机':'控制台')+' / '+d.state+"
    "' / '+d.n+' / '+d.count+'台';"
    "var rs=byId('list').querySelectorAll('.st');"
    "for(var i=0;i<rs.length;i++)rs[i].className='st'+(String(rs[i].getAttribute('data-k'))===String(d.key)?' cur':'');"
    "};x.send();}"
    "renderCtl();renderForm();loadAll();refresh();setInterval(refresh,2000);";

static esp_err_t manage_handler(httpd_req_t *req)
{
    return send_html(req, MANAGE_HTML);
}

static esp_err_t manage_js_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/javascript; charset=utf-8");
    return httpd_resp_send(req, MANAGE_JS, HTTPD_RESP_USE_STRLEN);
}

esp_err_t app_provision_start(void)
{
    if (s_active) return ESP_OK;
    if (s_ap_netif == NULL) {
        s_ap_netif = esp_netif_create_default_wifi_ap();
        if (s_ap_netif == NULL) return ESP_ERR_NO_MEM;
        esp_netif_ip_info_t ip = {0};
        ip.ip.addr = esp_ip4addr_aton("192.168.4.1");
        ip.gw.addr = ip.ip.addr;
        ip.netmask.addr = esp_ip4addr_aton("255.255.255.0");
        esp_netif_dhcps_stop(s_ap_netif);
        esp_netif_set_ip_info(s_ap_netif, &ip);
        esp_netif_dhcps_start(s_ap_netif);
    }

    wifi_config_t ap_cfg = {0};
    snprintf((char *)ap_cfg.ap.ssid, sizeof(ap_cfg.ap.ssid), APP_PROVISION_AP_SSID);
    ap_cfg.ap.ssid_len = strlen((const char *)ap_cfg.ap.ssid);
    snprintf((char *)ap_cfg.ap.password, sizeof(ap_cfg.ap.password), APP_PROVISION_AP_PASS);
    ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap_cfg.ap.max_connection = 4;
    // Reopening provisioning is possible while a STA link is running (the
    // device normally switches to plain STA after connecting, which removes
    // the AP). Restart Wi-Fi cleanly in APSTA so the hotspot is guaranteed to
    // come back regardless of the previous mode; otherwise the UI would claim
    // the hotspot is on while no AP exists.
    esp_err_t err = esp_wifi_stop();
    if (err != ESP_OK && err != ESP_ERR_WIFI_STATE) return err;
    err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_AP, &ap_cfg);
    if (err == ESP_OK) err = esp_wifi_start();
    if (err != ESP_OK && err != ESP_ERR_WIFI_STATE) return err;

    httpd_config_t httpd_cfg = HTTPD_DEFAULT_CONFIG();
    httpd_cfg.server_port = 80;
    httpd_cfg.max_uri_handlers = 10;
    err = httpd_start(&s_httpd, &httpd_cfg);
    if (err != ESP_OK) return err;
    httpd_uri_t root = {.uri = "/", .method = HTTP_GET, .handler = root_handler};
    httpd_uri_t save = {.uri = "/save", .method = HTTP_POST, .handler = save_handler};
    httpd_uri_t scan = {.uri = "/scan", .method = HTTP_GET, .handler = scan_handler};
    httpd_uri_t action = {.uri = "/action", .method = HTTP_POST, .handler = action_handler};
    httpd_uri_t stations = {.uri = "/stations", .method = HTTP_GET, .handler = stations_handler};
    httpd_uri_t status = {.uri = "/status", .method = HTTP_GET, .handler = status_handler};
    httpd_uri_t station = {.uri = "/station", .method = HTTP_POST, .handler = station_handler};
    httpd_uri_t control = {.uri = "/control", .method = HTTP_POST, .handler = control_handler};
    httpd_uri_t manage = {.uri = "/manage", .method = HTTP_GET, .handler = manage_handler};
    httpd_uri_t manage_js = {.uri = "/manage.js", .method = HTTP_GET, .handler = manage_js_handler};
    (void)httpd_register_uri_handler(s_httpd, &root);
    (void)httpd_register_uri_handler(s_httpd, &save);
    (void)httpd_register_uri_handler(s_httpd, &scan);
    (void)httpd_register_uri_handler(s_httpd, &action);
    (void)httpd_register_uri_handler(s_httpd, &stations);
    (void)httpd_register_uri_handler(s_httpd, &status);
    (void)httpd_register_uri_handler(s_httpd, &station);
    (void)httpd_register_uri_handler(s_httpd, &control);
    (void)httpd_register_uri_handler(s_httpd, &manage);
    (void)httpd_register_uri_handler(s_httpd, &manage_js);

    s_active = true;
    ESP_LOGI(TAG, "配网页面已启动: 192.168.4.1");
    return ESP_OK;
}

void app_provision_stop(void)
{
    if (s_httpd) {
        httpd_stop(s_httpd);
        s_httpd = NULL;
    }
    if (s_active) {
        (void)esp_wifi_stop();
    }
    s_active = false;
}

bool app_provision_active(void)
{
    return s_active;
}

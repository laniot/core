#include "iot_admin_server.h"
#include "esp_log.h"
#include "esp_https_server.h"
#include "esp_tls.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/pk.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_mac.h"
#include "app_config.h"
#include "uart_service.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "mbedtls/base64.h"
#include "esp_http_server.h"
#include "sdkconfig.h"
#include "wss_service.h"
#include "tcp_server_service.h"
// no direct WS includes here; WSS implemented in wss_service.c
#include "esp_timer.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "wifi_manager.h"
#include "cert_manager.h"
#include "shared.h"
#include "string.h"
#include "stdlib.h"

static const char *TAG = "IOT_ADMIN_SERVER";

// Server instance
static httpd_handle_t iot_admin_server = NULL;

// Keep certificate data alive for the duration of the server
// Global certificate data (like Arduino g_cert and g_key)
static char *g_cert = NULL;
static char *g_key = NULL;
static size_t g_cert_len = 0;
static size_t g_key_len = 0;

// Root CA to download
static const char CA_CRT_PEM[] =
"-----BEGIN CERTIFICATE-----\n"
"MIIFEzCCAvugAwIBAgIUYDnimcazrQkn6VasT/bwOW4lG44wDQYJKoZIhvcNAQEL\n"
"BQAwGTEXMBUGA1UEAwwOR0MtSU9UIFJvb3QgQ0EwHhcNMjUwOTExMTYyMTIwWhcN\n"
"MzUwOTA5MTYyMTIwWjAZMRcwFQYDVQQDDA5HQy1JT1QgUm9vdCBDQTCCAiIwDQYJ\n"
"KoZIhvcNAQEBBQADggIPADCCAgoCggIBAK1+cFoErg1/a+n52vhijA+wSKY5FzeQ\n"
"qjqR4lp6SxwW9iJj6OrY5GTLexjijT1WiBXcIRkg2VglexQaWuAiRb4Znu1OiZYM\n"
"uqtU2xyk+ANUI1lJDoXH6G0OCiznqm9EESEGMvzvq1utxZNp8/KBaj9ojbPlslHY\n"
"IlA9gt+mOf1z7qTKct07xEcEzsEm1ms29RZtKGUg7Dyp8qgi1VX/7EWdoyiRpJak\n"
"jWU5daswtILNpJsO6te0jDl8Y9YxFo3U+7IYXu5Y7poAciZ3wu+NWd/RIfxoBvMd\n"
"nuruagpdOroyCFKCrxJuTMd3QOps8JGx44ofhYPEUSELUxqSQd2FkbN+fiV9YY9g\n"
"+EmpfDPWYOJnEf9o9a4lvFZHB/en+P2qVrvttwgYojkL4FqT8lqstIAiOz8+Sz0Y\n"
"1qN+gvhLVDuymuNEDPSMcWL6+dMb0gnjjyGhEztgmF3JyaGZBGc14ehEFtH15xSF\n"
"StPDXLZ/VJrmbGlRDz5kWYUueKr1m5GaLmJY2RnEAKJwk/kD6wTmqmlgIQzBO7C+\n"
"UVZhcNUcHnDyGPAqZnD0WIOnL1pitPXkZRnwND62++ZyHHGj2n/fu0QRcGjWPwDW\n"
"jioHHBA2kGZYaowavdQado1qWMFmqwqgmu6ICfeTijnSfvDGcsMGgll5HdNpZi8z\n"
"RnRco3keY7pDAgMBAAGjUzBRMB0GA1UdDgQWBBQ6j/b+09tMM/UiR0u9b2mLfu5S\n"
"TjAfBgNVHSMEGDAWgBQ6j/b+09tMM/UiR0u9b2mLfu5STjAPBgNVHRMBAf8EBTAD\n"
"AQH/MA0GCSqGSIb3DQEBCwUAA4ICAQCHmWxyZ0KB3tBWVuGmrAYZJ9Dfc+r03pPv\n"
"0GiMAc4TlYxtb1o/Sf0W4vBiagadfeBpZB4kZ4wXVfC98aUegSbRGoygnHUjpFj0\n"
"I3EwshRq6S3C06fa7v1/cbSO9GyY/jsT2p2QLsE4fX+wk23HHJMvrPJ76xln/d+N\n"
"IAdinf4NjFy1UynU3wT2jQrU2vatBP5Tgpgo/NiKAYt1hJDvd5W3S3d9YMQsmx2B\n"
"BwEBlGQ3qKFLQ+sh/a0G6mdGrKUNW1eAPi9H4d9wMTl/57PynlU2C4qvfDoOEgaA\n"
"t5x9BPXgDWOaCsxEHKuB7hDdK8aWlC4H5ji23G0KOBFl12mv86cwyEiDIm1F9uIw\n"
"2lc1S6GL2+5yUM01G7qcsvQqLhoX9RyGA3QU85m0sxbdIy9qMi+9+0+nDp76+Fo6\n"
"z/ynDDNk9DECoXbD5eBtx87IqmY66FENCXlzTV1OlO3bBLa/E/HHkuf3NsYa2i5h\n"
"2S2z/De9mqQBUc5Hsro4r5gyBxxiHMQ90VtLKhV42T32R1wBJnhJ0hDtiPSGD5jS\n"
"U03auWnhTaiPsPKwdSRj3nHUHmZsz2QtLP/6QpcXerh4BvIQJkvnCLKtnyI8BPTo\n"
"4kSj9tqUkjbjF04BTZywWRwGQSFc9jrX/jw7ugEe2BEs4lUSdDwEYaUngver08o6\n"
"Q5aG5im4Ug==\n"
"-----END CERTIFICATE-----\n";

static void sanitize_pem(char **pem_buf, size_t *pem_len)
{
    if (pem_buf == NULL || *pem_buf == NULL || pem_len == NULL) {
        return;
    }
    char *src = *pem_buf;
    size_t len = *pem_len;
    // Allocate worst-case same size + null
    char *dst = (char*)malloc(len + 1);
    if (!dst) return;
    size_t w = 0;
    for (size_t r = 0; r < len; r++) {
        char c = src[r];
        if (c == '\r') {
            continue; // drop CR to normalize to LF
        }
        dst[w++] = c;
    }
    // Ensure single trailing newline
    if (w == 0 || dst[w-1] != '\n') {
        dst[w++] = '\n';
    }
    dst[w] = '\0';
    free(*pem_buf);
    *pem_buf = dst;
    *pem_len = w;
}

// External event group
extern EventGroupHandle_t wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_AP_MODE_BIT BIT1

// IoT Admin Portal HTML
static const char* iot_admin_html = 
"<!DOCTYPE html>"
"<html lang='en'>"
"<head>"
"<meta charset='utf-8'>"
"<meta name='viewport' content='width=device-width, initial-scale=1'>"
"<title>GC‑IOT Admin</title>"
"<style>"
":root{--green:#1db954;--green2:#15a74a;--dark:#0e2a1b;--ink:#0f172a;--bg:#f5f7f5;--panel:#ffffff;--line:#e5e7eb;--muted:#6b7280}"
"*{box-sizing:border-box} html,body{height:100%} body{margin:0;background:var(--bg);color:var(--ink);font:14px/1.45 system-ui,Segoe UI,Roboto,Ubuntu}"
".app{display:grid;grid-template-columns:220px 1fr;grid-template-rows:56px 1fr;height:100vh}"
".sidebar{grid-row:1/span 2;background:linear-gradient(180deg,var(--dark),#0f311e);color:#e7f6ec;display:flex;flex-direction:column}"
".brand{padding:16px 16px;font-weight:700;letter-spacing:.5px;border-bottom:1px solid rgba(255,255,255,.1)}"
".menu{padding:8px} .menu a{display:block;color:#e7f6ec;text-decoration:none;padding:10px 12px;border-left:3px solid transparent;border-radius:6px;margin:2px 4px}"
".menu a:hover{background:rgba(255,255,255,.06)} .menu a.active{border-color:var(--green);background:rgba(29,185,84,.12)}"
".header{grid-column:2;background:linear-gradient(90deg,#0f311e,var(--dark));color:#cfeedd;display:flex;align-items:center;justify-content:space-between;padding:0 16px;position:sticky;top:0;z-index:1}"
".header .title{font-weight:700} .header .right{font-size:12px;color:#e7f6ec}"
".content{grid-column:2;overflow:auto;padding:16px;display:flex;flex-direction:column}"
".footer{margin-top:auto;padding:16px 0;text-align:center;font-size:11px;color:rgba(0,0,0,.25)}"
".panel{background:var(--panel);border:1px solid var(--line);border-radius:12px;box-shadow:0 8px 24px rgba(0,0,0,.06);padding:16px}"
".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(220px,1fr));gap:12px}"
".card{border:1px solid var(--line);border-radius:12px;padding:12px} .k{font-size:12px;color:var(--muted)} .v{margin-top:4px;font-weight:600}"
".btn{appearance:none;border:0;border-radius:10px;background:var(--green);color:#fff;padding:10px 14px;cursor:pointer} .btn:disabled{opacity:.6}"
".row{display:flex;gap:10px;flex-wrap:wrap} input,select{border:1px solid var(--line);border-radius:8px;padding:8px 10px} label{font-size:12px;color:var(--muted);display:block;margin-bottom:4px}"
"</style>"
"</head>"
"<body>"
"<div class='app'>"
"  <aside class='sidebar'>"
"    <div class='brand'>LAN‑IOT</div>"
"    <nav class='menu'>"
"      <a href='#status' id='m-status'>Status</a>"
""
"      <a href='#serial' id='m-serial'>Serial Port</a>"
"      <a href='#services' id='m-services'>Services</a>"
"      <a href='#admin' id='m-admin'>Administration</a>"
"      <a href='#download' id='m-download'>Download CA root</a>"
"      <a href='#reset' id='m-reset'>Wipe & Reset</a>"
"    </nav>"
"  </aside>"
"  <header class='header'><div class='title'>Admin Portal</div><div class='right' id='hdr'></div></header>"
"  <main class='content'><div class='panel' id='view'>Loading…</div><div class='footer'>Powered by LAN-IOT &copy; <a href='https://github.com/carloshuggins' target='_blank' style='color:inherit;text-decoration:none;'>Carlos Huggins</a></div></main>"
"</div>"
"<script>"
"const menu=[['status','Status'],['serial','Serial Port'],['services','Services'],['admin','Administration'],['download','Download CA root'],['reset','Reset']];"
"function setActive(k){menu.forEach(([id])=>{const a=document.getElementById('m-'+id);if(a)a.classList.toggle('active',location.hash==='#'+id)});}"
"async function jget(u){const r=await fetch(u); if(!r.ok) throw new Error(await r.text()); return r.json();}"
"async function jpost(u){const r=await fetch(u,{method:'POST'}); if(!r.ok) throw new Error(await r.text()); return r.text();}"
"function card(k,v){return `<div class=card><div class=k>${k}</div><div class=v>${v}</div></div>`}"
"async function renderStatus(){ const s=await jget('/api/status'); document.getElementById('hdr').textContent = 'Online'; document.getElementById('view').innerHTML = `"
"  <h2>Device Status</h2>"
"  <div class=grid>"
"    ${card('Device ID', s.device_id || 'LAN-IOT')}"
"    ${card('SSID', s.ssid || '—')}"
"    ${card('MAC', s.mac || '—')}"
"    ${card('Signal (dBm)', (s.signal_dbm!==undefined?s.signal_dbm:'—'))}"
"    ${card('IP', s.ip || '—')}"
"    ${card('Running Time', (s.uptime_s!==undefined? (Math.floor(s.uptime_s/86400)+'d '+('0'+Math.floor((s.uptime_s%86400)/3600)).slice(-2)+':'+('0'+Math.floor((s.uptime_s%3600)/60)).slice(-2)+':'+('0'+(s.uptime_s%60)).slice(-2)) : '—'))}"
"  </div>`;}"
"async function renderSerial(){ try{"
" const r=await fetch('/serial');"
" const html=await r.text();"
" const view=document.getElementById('view');"
" view.innerHTML=html;"
" const scripts=[...view.querySelectorAll('script')];"
" for(const sc of scripts){ const s=document.createElement('script'); if(sc.src){ s.src=sc.src; } else { s.textContent=sc.textContent; } document.body.appendChild(s); s.remove(); }"
" }catch(e){ document.getElementById('view').innerHTML='<div class=card><h2>Serial Port</h2><p>Failed to load page.</p></div>'; }}"
"async function renderServices(){ let s={wss:false,tcp:false,tcp_port:5000}; try{ s=await jget('/api/services'); }catch(e){} document.getElementById('view').innerHTML = `"
"  <h2>Services</h2>"
"  <div style='display:grid;gap:16px'>"
"    <div class='card'>"
"      <h3 style='margin:0 0 12px 0;font-size:18px'>Web Socket Secure</h3>"
"      <label style='display:flex;align-items:center;gap:10px;cursor:pointer'>"
"        <input id='wss' type='checkbox' ${s.wss?'checked':''}>"
"        <span>Enable WebSocket Secure service</span>"
"      </label>"
"    </div>"
"    <div class='card'>"
"      <h3 style='margin:0 0 12px 0;font-size:18px'>TCP Server</h3>"
"      <label style='display:flex;align-items:center;gap:10px;cursor:pointer;margin-bottom:12px'>"
"        <input id='tcp' type='checkbox' ${s.tcp?'checked':''}>"
"        <span>Enable TCP server</span>"
"      </label>"
"      <div id='tcpPortDiv' style='display:${s.tcp?'block':'none'}'>"
"        <label style='display:block;margin-bottom:6px;font-weight:500'>TCP Port</label>"
"        <input id='tcpPort' type='number' value='${s.tcp_port}' min='1' max='65535' style='width:120px;height:32px;padding:4px;border:1px solid #ccc;border-radius:4px'>"
"      </div>"
"    </div>"
"  </div>"
"  <div class='row' style='margin-top:20px'><button class='btn' id='saveSvc'>Save Changes</button></div>"
"`; document.getElementById('tcp').onchange=()=>{ document.getElementById('tcpPortDiv').style.display=document.getElementById('tcp').checked?'block':'none'; }; document.getElementById('saveSvc').onclick=async()=>{ const w=document.getElementById('wss').checked; const t=document.getElementById('tcp').checked; const p=document.getElementById('tcpPort').value; const q=new URLSearchParams({wss:w?'1':'0',tcp:t?'1':'0',tcp_port:p}); await fetch('/api/services/set?'+q.toString(),{method:'POST'}); alert('Saved'); }; }"
"async function renderAdmin(){ let a={user:'admin',log_verbosity:0}; try{ a=await jget('/api/admin'); }catch(e){} document.getElementById('view').innerHTML = `"
"  <h2>Administration</h2>"
"  <div class=row><div><label>Username</label><input id=u value='${a.user}'></div><div><label>New password</label><input id=p type=password placeholder='leave empty to keep'></div></div>"
"  <div class=row style='margin-top:10px'><div><label>Log Verbosity</label><select id=verbosity style='height:32px;padding:4px;border:1px solid #ccc;border-radius:4px'>"
"    <option value=0 ${a.log_verbosity==0?'selected':''}>ERROR (0)</option>"
"    <option value=1 ${a.log_verbosity==1?'selected':''}>WARN (1)</option>"
"    <option value=2 ${a.log_verbosity==2?'selected':''}>INFO (2)</option>"
"    <option value=3 ${a.log_verbosity==3?'selected':''}>DEBUG (3)</option>"
"    <option value=4 ${a.log_verbosity==4?'selected':''}>VERBOSE (4)</option>"
"  </select></div></div>"
"  <div class=row style='margin-top:14px'><button class=btn id=save>Update</button></div>`; document.getElementById('save').onclick=async()=>{ const u=document.getElementById('u').value; const p=document.getElementById('p').value; const verbosity=document.getElementById('verbosity').value; const q=new URLSearchParams({user:u}); if(p){ q.set('pass',p); } q.set('log_verbosity',verbosity); await fetch('/api/admin/setPassword?'+q.toString(),{method:'POST'}); alert('Updated'); }; }"
"async function renderDownload(){ window.location='/ca.crt'; document.getElementById('view').innerHTML = `<h2>Download</h2><p>Your download should begin automatically.</p>`;}"
"async function renderReset(){ document.getElementById('view').innerHTML = `"
"<div style='position:fixed;inset:0;display:flex;align-items:center;justify-content:center;background:rgba(0,0,0,.4)'>"
"  <div class='panel' style='max-width:420px'>"
"    <h2>Wipe & Reset</h2>"
"    <p>This will erase Wi‑Fi credentials and reset the admin password to <b>admin</b>. Proceed?</p>"
"    <div class='row' style='justify-content:flex-end'>"
"      <button class='btn' id='ok'>OK</button>"
"      <button class='btn' style='background:#6b7280' id='cancel'>Cancel</button>"
"    </div>"
"  </div>"
"</div>`; document.getElementById('cancel').onclick=()=>{location.hash='#status'}; document.getElementById('ok').onclick=async()=>{ await jpost('/api/wipe'); document.getElementById('view').innerHTML = `<h2>Reset</h2><p>Rebooting…</p>`; }; }"
"async function route(){ const h=(location.hash||'#status').slice(1); setActive(h); switch(h){case 'status':return renderStatus(); case 'serial':return renderSerial(); case 'services':return renderServices(); case 'admin':return renderAdmin(); case 'download':return renderDownload(); case 'reset':return renderReset(); default: location.hash='#status'; }}"
"addEventListener('hashchange', route); route();"
"</script>"
"</body>"
"</html>";

// HTTPS handlers
static char admin_user[32] = APP_CFG_ADMIN_USER_DEFAULT;
static char admin_pass[64] = APP_CFG_ADMIN_PASS_DEFAULT;
static char expected_auth_header[160] = ""; // "Basic base64(user:pass)"
// Services state (persisted)
static bool service_wss_enabled = false;
// Log verbosity level (0=ERROR, 1=WARN, 2=INFO, 3=DEBUG, 4=VERBOSE)
static uint8_t log_verbosity = APP_CFG_LOG_VERBOSITY_DEFAULT;

// WSS worker moved to wss_service.c

static void admin_build_expected_auth(void)
{
    char up[96];
    int up_len = snprintf(up, sizeof(up), "%s:%s", admin_user, admin_pass);
    unsigned char b64[128]; size_t olen = 0;
    int rc = mbedtls_base64_encode(b64, sizeof(b64), &olen, (const unsigned char*)up, (size_t)up_len);
    if (rc == 0 && olen < sizeof(b64)) {
        b64[olen] = '\0';
        snprintf(expected_auth_header, sizeof(expected_auth_header), "Basic %s", (const char*)b64);
    } else {
        expected_auth_header[0] = '\0';
    }
}

// Apply runtime log level based on verbosity setting
static void apply_runtime_log_level(void)
{
    esp_log_level_t esp_level;
    const char* level_name;
    switch (log_verbosity) {
        case 0: esp_level = ESP_LOG_ERROR; level_name = "ERROR"; break;
        case 1: esp_level = ESP_LOG_WARN; level_name = "WARN"; break;
        case 2: esp_level = ESP_LOG_INFO; level_name = "INFO"; break;
        case 3: esp_level = ESP_LOG_DEBUG; level_name = "DEBUG"; break;
        case 4: esp_level = ESP_LOG_VERBOSE; level_name = "VERBOSE"; break;
        default: esp_level = ESP_LOG_ERROR; level_name = "ERROR"; break;
    }
    esp_log_level_set("*", esp_level);
    ESP_LOGI(TAG, "Log verbosity changed to %s (level %d)", level_name, log_verbosity);
}

static void admin_load_creds(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open("admin", NVS_READONLY, &h);
    if (err == ESP_OK) {
        size_t ulen = sizeof(admin_user);
        size_t plen = sizeof(admin_pass);
        if (nvs_get_str(h, "user", admin_user, &ulen) != ESP_OK) {
            strcpy(admin_user, "admin");
        }
        if (nvs_get_str(h, "pass", admin_pass, &plen) != ESP_OK) {
            strcpy(admin_pass, "admin");
        }
        uint8_t verbosity = APP_CFG_LOG_VERBOSITY_DEFAULT;
        nvs_get_u8(h, "log_verbosity", &verbosity);
        log_verbosity = verbosity;
        nvs_close(h);
    } else {
        // Initialize defaults
        nvs_open("admin", NVS_READWRITE, &h);
        if (h) {
            nvs_set_str(h, "user", admin_user);
            nvs_set_str(h, "pass", admin_pass);
            nvs_set_u8(h, "log_verbosity", APP_CFG_LOG_VERBOSITY_DEFAULT);
            nvs_commit(h);
            nvs_close(h);
        }
    }
    admin_build_expected_auth();
    apply_runtime_log_level();
}

static bool require_basic_auth(httpd_req_t *req)
{
    size_t len = httpd_req_get_hdr_value_len(req, "Authorization");
    if (len <= 0) {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"" APP_CFG_ADMIN_REALM "\"");
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        httpd_resp_send(req, "Authentication required", HTTPD_RESP_USE_STRLEN);
        return false;
    }
    char hdr[192];
    if (len + 1 > sizeof(hdr)) return false;
    httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr));
    if (expected_auth_header[0] == '\0') admin_build_expected_auth();
    if (strcmp(hdr, expected_auth_header) != 0) {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"" APP_CFG_ADMIN_REALM "\"");
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        httpd_resp_send(req, "Invalid credentials", HTTPD_RESP_USE_STRLEN);
        return false;
    }
    return true;
}

// WSS state persisted in wss_service.c now
esp_err_t iot_admin_root_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "IoT Admin root page requested");
    if (!require_basic_auth(req)) return ESP_OK;
    
    // Always serve the admin portal (this server only runs when connected and secured)
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_send(req, iot_admin_html, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t iot_admin_status_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "IoT Admin status requested");
    if (!require_basic_auth(req)) return ESP_OK;
    
    EventBits_t bits = xEventGroupGetBits(wifi_event_group);
    
    cJSON *response = cJSON_CreateObject();
    cJSON_AddBoolToObject(response, "connected", (bits & WIFI_CONNECTED_BIT) ? true : false);
    cJSON_AddStringToObject(response, "mode", "admin");
    char dev_name[32] = {0};
    get_device_name(dev_name, sizeof(dev_name));
    cJSON_AddStringToObject(response, "device_id", dev_name);

    // MAC address
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    // SSID and RSSI
    wifi_ap_record_t ap = {0};
    char ssid_str[33] = "";
    int rssi = 0;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        memcpy(ssid_str, ap.ssid, sizeof(ap.ssid));
        ssid_str[32] = '\0';
        rssi = ap.rssi; // dBm
    }

    // IP address
    char ip_str[16] = "";
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (sta) {
        esp_netif_ip_info_t ipi; memset(&ipi, 0, sizeof(ipi));
        if (esp_netif_get_ip_info(sta, &ipi) == ESP_OK) {
            snprintf(ip_str, sizeof(ip_str), "%d.%d.%d.%d",
                     IP2STR(&ipi.ip));
        }
    }

    // Uptime seconds
    uint64_t up_sec = (uint64_t)(esp_timer_get_time() / 1000000ULL);

    cJSON_AddStringToObject(response, "ssid", ssid_str);
    cJSON_AddStringToObject(response, "mac", mac_str);
    cJSON_AddNumberToObject(response, "signal_dbm", rssi);
    cJSON_AddStringToObject(response, "ip", ip_str);
    cJSON_AddNumberToObject(response, "uptime_s", (double)up_sec);
    
    char *response_string = cJSON_Print(response);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_send(req, response_string, HTTPD_RESP_USE_STRLEN);
    
    free(response_string);
    cJSON_Delete(response);
    
    return ESP_OK;
}

esp_err_t iot_admin_system_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "IoT Admin system info requested");
    if (!require_basic_auth(req)) return ESP_OK;
    
    cJSON *response = cJSON_CreateObject();
    cJSON_AddStringToObject(response, "status", "operational");
    cJSON_AddStringToObject(response, "message", "All systems operational. Secure communication established.");
    cJSON_AddNumberToObject(response, "uptime", esp_timer_get_time() / 1000000);  // seconds
    cJSON_AddStringToObject(response, "version", "1.0.0");
    
    char *response_string = cJSON_Print(response);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_send(req, response_string, HTTPD_RESP_USE_STRLEN);
    
    free(response_string);
    cJSON_Delete(response);
    
    return ESP_OK;
}

// Server management functions
static esp_err_t iot_admin_ca_download_handler(httpd_req_t *req)
{
    if (!require_basic_auth(req)) return ESP_OK;
    // Serve static CA root
    httpd_resp_set_type(req, "application/x-pem-file");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"ca.crt\"");
    httpd_resp_send(req, CA_CRT_PEM, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t iot_admin_wipe_handler(httpd_req_t *req)
{
    if (!require_basic_auth(req)) return ESP_OK;
    // Erase WiFi SSID in NVS and reset admin password
    nvs_handle_t h;
    if (nvs_open("wifi_config", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "ssid");
        nvs_erase_key(h, "password");
        nvs_erase_key(h, "configured");
        nvs_commit(h);
        nvs_close(h);
    }
    if (nvs_open("admin", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "user", "admin");
        nvs_set_str(h, "pass", "admin");
        nvs_commit(h);
        nvs_close(h);
    }
    strcpy(admin_user, "admin");
    strcpy(admin_pass, "admin");
    admin_build_expected_auth();
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_send(req, "OK", HTTPD_RESP_USE_STRLEN);
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
    return ESP_OK;
}

static esp_err_t iot_admin_get_admin_handler(httpd_req_t *req)
{
    if (!require_basic_auth(req)) return ESP_OK;
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "user", admin_user);
    cJSON_AddNumberToObject(j, "log_verbosity", log_verbosity);
    char *s = cJSON_Print(j);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_send(req, s, HTTPD_RESP_USE_STRLEN);
    free(s); cJSON_Delete(j);
    return ESP_OK;
}

static esp_err_t iot_admin_set_password_handler(httpd_req_t *req)
{
    if (!require_basic_auth(req)) return ESP_OK;
    // Parse query parameters: user, pass, log_verbosity
    int qlen = httpd_req_get_url_query_len(req) + 1;
    char *query = NULL;
    if (qlen > 1) {
        query = malloc(qlen);
        if (query) httpd_req_get_url_query_str(req, query, qlen);
    }
    char user[32] = {0}; char pass[64] = {0}; char verbosity[8] = {0};
    if (query) {
        httpd_query_key_value(query, "user", user, sizeof(user));
        httpd_query_key_value(query, "pass", pass, sizeof(pass));
        httpd_query_key_value(query, "log_verbosity", verbosity, sizeof(verbosity));
    }
    if (user[0] == '\0') strncpy(user, admin_user, sizeof(user)-1);
    // Save to NVS
    nvs_handle_t h;
    if (nvs_open("admin", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "user", user);
        if (pass[0] != '\0') {
            nvs_set_str(h, "pass", pass);
        }
        if (verbosity[0] != '\0') {
            int new_verbosity = atoi(verbosity);
            if (new_verbosity >= 0 && new_verbosity <= 4) {
                log_verbosity = new_verbosity;
            }
        }
        nvs_set_u8(h, "log_verbosity", log_verbosity);
        nvs_commit(h);
        nvs_close(h);
        strncpy(admin_user, user, sizeof(admin_user)-1);
        if (pass[0] != '\0') {
            strncpy(admin_pass, pass, sizeof(admin_pass)-1);
        }
        admin_build_expected_auth();
        apply_runtime_log_level();
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        httpd_resp_send(req, "OK", HTTPD_RESP_USE_STRLEN);
    } else {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_send(req, "NVS error", HTTPD_RESP_USE_STRLEN);
    }
    free(query);
    return ESP_OK;
}

static esp_err_t iot_services_get_handler(httpd_req_t *req)
{
    if (!require_basic_auth(req)) return ESP_OK;
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "wss", wss_service_is_enabled());
    cJSON_AddBoolToObject(j, "tcp", tcp_server_service_is_enabled());
    cJSON_AddNumberToObject(j, "tcp_port", tcp_server_service_get_port());
    char *s = cJSON_Print(j);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_send(req, s, HTTPD_RESP_USE_STRLEN);
    free(s); cJSON_Delete(j);
    return ESP_OK;
}

static esp_err_t iot_services_set_handler(httpd_req_t *req)
{
    if (!require_basic_auth(req)) return ESP_OK;
    int qlen = httpd_req_get_url_query_len(req) + 1;
    char *query = NULL; if (qlen > 1) { query = malloc(qlen); if (query) httpd_req_get_url_query_str(req, query, qlen); }
    
    // Handle WSS service
    char w[4] = {0}; if (query) httpd_query_key_value(query, "wss", w, sizeof(w));
    service_wss_enabled = (w[0] == '1');
    wss_service_set_enabled(service_wss_enabled);
    // Ensure handler state matches new setting without reboot
    wss_service_maybe_register_ws(iot_admin_server, NULL);
    
    // Handle TCP server service
    char tcp[4] = {0}; if (query) httpd_query_key_value(query, "tcp", tcp, sizeof(tcp));
    bool tcp_enabled = (tcp[0] == '1');
    tcp_server_service_set_enabled(tcp_enabled);
    
    // Handle TCP port
    char port_str[8] = {0}; if (query) httpd_query_key_value(query, "tcp_port", port_str, sizeof(port_str));
    if (port_str[0] != '\0') {
        uint16_t port = (uint16_t)atoi(port_str);
        if (port > 0) {
            tcp_server_service_set_port(port);
        }
    }
    
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_send(req, "OK", HTTPD_RESP_USE_STRLEN);
    free(query);
    return ESP_OK;
}

// -------- Secure WebSocket (WSS) endpoint --------
// WSS handler moved to wss_service.c
esp_err_t iot_admin_server_start(void)
{
    ESP_LOGI(TAG, "Starting IoT Admin Server");
    
    // Check if we have certificates
    if (!cert_manager_has_certificates()) {
        ESP_LOGE(TAG, "No certificates available for HTTPS server");
        return ESP_FAIL;
    }
    
    // Load certificates
    cert_data_t cert_data;
    if (cert_manager_load_certificates(&cert_data) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to load certificates");
        return ESP_FAIL;
    }
    
    httpd_ssl_config_t config = HTTPD_SSL_CONFIG_DEFAULT();
    config.httpd.server_port = 443;
    config.httpd.max_uri_handlers = 30;
    config.httpd.max_resp_headers = 8;
    config.httpd.backlog_conn = 5;
    // Allow handlers to match URIs with query strings
    config.httpd.uri_match_fn = httpd_uri_match_wildcard;
    // Store certificates in global variables like Arduino code
    // Clean up any existing global certificate data
    if (g_cert) {
        free(g_cert);
        g_cert = NULL;
    }
    if (g_key) {
        free(g_key);
        g_key = NULL;
    }
    
    // Use full certificate chain provided by signer
    g_cert_len = strlen(cert_data.server_crt_pem);
    if (g_cert_len == 0) {
        ESP_LOGE(TAG, "Empty server certificate");
        cert_manager_cleanup(&cert_data);
        return ESP_FAIL;
    }
    g_cert = malloc(g_cert_len + 1);
    if (g_cert == NULL) {
        ESP_LOGE(TAG, "Failed to allocate memory for certificate");
        cert_manager_cleanup(&cert_data);
        return ESP_FAIL;
    }
    memcpy(g_cert, cert_data.server_crt_pem, g_cert_len + 1);
    
    g_key_len = strlen(cert_data.device_key_pem);
    g_key = malloc(g_key_len + 1);
    if (g_key == NULL) {
        ESP_LOGE(TAG, "Failed to allocate memory for private key");
        free(g_cert);
        g_cert = NULL;
        cert_manager_cleanup(&cert_data);
        return ESP_FAIL;
    }
    strcpy(g_key, cert_data.device_key_pem);

    // Normalize PEM line endings and guarantee trailing newline
    sanitize_pem(&g_cert, &g_cert_len);
    sanitize_pem(&g_key, &g_key_len);
    
    // Debug logging
    ESP_LOGI(TAG, "Global certificate data stored:");
    ESP_LOGI(TAG, "Certificate length: %d", g_cert_len);
    ESP_LOGI(TAG, "Private key length: %d", g_key_len);
    ESP_LOGI(TAG, "Certificate starts with: %.50s", g_cert);
    ESP_LOGI(TAG, "Certificate ends with: %.50s", g_cert + g_cert_len - 50);
    ESP_LOGI(TAG, "Private key starts with: %.50s", g_key);
    
    // Pre-validate PEMs with mbedTLS to catch formatting issues early
    mbedtls_x509_crt tmp_crt;
    mbedtls_pk_context tmp_pk;
    mbedtls_x509_crt_init(&tmp_crt);
    mbedtls_pk_init(&tmp_pk);
    int mret = mbedtls_x509_crt_parse(&tmp_crt, (const unsigned char*)g_cert, g_cert_len + 1);
    if (mret != 0) {
        ESP_LOGE(TAG, "Pre-parse cert failed: -0x%04x", -mret);
        ESP_LOGE(TAG, "Cert head: %.80s", g_cert);
    }
    mret = mbedtls_pk_parse_key(&tmp_pk, (const unsigned char*)g_key, g_key_len + 1, NULL, 0, NULL, NULL);
    if (mret != 0) {
        ESP_LOGE(TAG, "Pre-parse key failed: -0x%04x", -mret);
        ESP_LOGE(TAG, "Key head: %.80s", g_key);
    }
    mbedtls_x509_crt_free(&tmp_crt);
    mbedtls_pk_free(&tmp_pk);
    
    // Configure HTTPS server with global certificate data
    config.servercert = (const uint8_t*)g_cert;
    // Pass lengths including the terminating null for PEM
    config.servercert_len = g_cert_len + 1;
    config.prvtkey_pem = (const uint8_t*)g_key;
    config.prvtkey_len = g_key_len + 1;
    
    ESP_LOGI(TAG, "IoT Admin Server config: port=%d, max_handlers=%d", config.httpd.server_port, config.httpd.max_uri_handlers);
    ESP_LOGI(TAG, "Device certificate length: %d", config.servercert_len);
    ESP_LOGI(TAG, "Private key length: %d", config.prvtkey_len);
    ESP_LOGI(TAG, "Device cert starts with: %.50s", g_cert);
    ESP_LOGI(TAG, "Private key starts with: %.50s", g_key);
    
    if (httpd_ssl_start(&iot_admin_server, &config) == ESP_OK) {
        // Load admin credentials and service state from NVS
        admin_load_creds();
        wss_service_init();
        // Register URI handlers
        httpd_uri_t root_uri = {
            .uri = "/",
            .method = HTTP_GET,
            .handler = iot_admin_root_handler,
            .user_ctx = NULL
        };
        httpd_register_uri_handler(iot_admin_server, &root_uri);
        
        httpd_uri_t status_uri = {
            .uri = "/api/status",
            .method = HTTP_GET,
            .handler = iot_admin_status_handler,
            .user_ctx = NULL
        };
        httpd_register_uri_handler(iot_admin_server, &status_uri);
        
        httpd_uri_t system_uri = {
            .uri = "/api/system",
            .method = HTTP_GET,
            .handler = iot_admin_system_handler,
            .user_ctx = NULL
        };
        httpd_register_uri_handler(iot_admin_server, &system_uri);
        
        httpd_uri_t ca_uri = {
            .uri = "/ca.crt",
            .method = HTTP_GET,
            .handler = iot_admin_ca_download_handler,
            .user_ctx = NULL
        };
        httpd_register_uri_handler(iot_admin_server, &ca_uri);
        
        httpd_uri_t wipe_uri = {
            .uri = "/api/wipe",
            .method = HTTP_POST,
            .handler = iot_admin_wipe_handler,
            .user_ctx = NULL
        };
        httpd_register_uri_handler(iot_admin_server, &wipe_uri);

        httpd_uri_t admin_get_uri = {
            .uri = "/api/admin",
            .method = HTTP_GET,
            .handler = iot_admin_get_admin_handler,
            .user_ctx = NULL
        };
        httpd_register_uri_handler(iot_admin_server, &admin_get_uri);

        httpd_uri_t admin_set_uri = {
            .uri = "/api/admin/setPassword*",
            .method = HTTP_POST,
            .handler = iot_admin_set_password_handler,
            .user_ctx = NULL
        };
        httpd_register_uri_handler(iot_admin_server, &admin_set_uri);

        httpd_uri_t svc_get_uri = {
            .uri = "/api/services",
            .method = HTTP_GET,
            .handler = iot_services_get_handler,
            .user_ctx = NULL
        };
        httpd_register_uri_handler(iot_admin_server, &svc_get_uri);

        httpd_uri_t svc_set_uri = {
            .uri = "/api/services/set*",
            .method = HTTP_POST,
            .handler = iot_services_set_handler,
            .user_ctx = NULL
        };
        httpd_register_uri_handler(iot_admin_server, &svc_set_uri);

        // UART Serial Port page and APIs (protected by Basic Auth)
        uart_service_init();
        // UI endpoint
        esp_err_t uart_ui(httpd_req_t *req)
        {
            if (!require_basic_auth(req)) return ESP_OK;
            uart_service_cfg_t c; uart_service_get_cfg(&c);
            
            const char *html_template = 
                "<div class='card'>"
                "  <h2>Settings</h2>"
                "  <div style='display:flex;gap:12px;margin-bottom:12px;align-items:end'>"
                "    <div><label style='display:block;margin-bottom:4px;font-size:12px'>Baud Rate</label><select id='uart_baud' style='height:32px;padding:4px;border:1px solid #ccc;border-radius:4px'>"
                "      <option value='9600'%s>9600</option>"
                "      <option value='19200'%s>19200</option>"
                "      <option value='38400'%s>38400</option>"
                "      <option value='57600'%s>57600</option>"
                "      <option value='115200'%s>115200</option>"
                "    </select></div>"
                "    <div><label style='display:block;margin-bottom:4px;font-size:12px'>Data Bits</label><select id='uart_dbits' style='height:32px;padding:4px;border:1px solid #ccc;border-radius:4px'>"
                "      <option value='5'%s>5</option>"
                "      <option value='6'%s>6</option>"
                "      <option value='7'%s>7</option>"
                "      <option value='8'%s>8</option>"
                "    </select></div>"
                "    <div><label style='display:block;margin-bottom:4px;font-size:12px'>Parity</label><select id='uart_parity' style='height:32px;padding:4px;border:1px solid #ccc;border-radius:4px'>"
                "      <option value='0'%s>None</option>"
                "      <option value='1'%s>Even</option>"
                "      <option value='2'%s>Odd</option>"
                "      <option value='3'%s>Mark</option>"
                "      <option value='4'%s>Space</option>"
                "    </select></div>"
                "    <div><label style='display:block;margin-bottom:4px;font-size:12px'>Stop Bits</label><select id='uart_sbits' style='height:32px;padding:4px;border:1px solid #ccc;border-radius:4px'>"
                "      <option value='1'%s>1</option>"
                "      <option value='2'%s>2</option>"
                "    </select></div>"
                "  </div>"
                "  <button class='btn' id='uart_save'>Save</button>"
                "</div>"
                "<div class='card' style='margin-top:16px'>"
                "  <h2>Terminal</h2>"
                "  <div style='margin-bottom:8px'>"
                "    <button class='btn' id='uart_conn' style='background:#28a745;color:white;border:none;padding:8px 16px;border-radius:4px;cursor:pointer;height:32px'>Connect</button>"
                "    <button id='uart_clear' style='background:transparent;color:#666;border:1px solid #666;padding:8px 16px;border-radius:4px;cursor:pointer;margin-left:8px;height:32px'>Clear</button>"
                "  </div>"
                "  <pre id='uart_term' style='height:200px;overflow:auto;background:#000;color:#0f0;padding:8px;border-radius:6px'></pre>"
                "</div>"
                "<script>"
                "(function(){"
                "  var uart_baud=document.getElementById('uart_baud');"
                "  var uart_dbits=document.getElementById('uart_dbits');"
                "  var uart_parity=document.getElementById('uart_parity');"
                "  var uart_sbits=document.getElementById('uart_sbits');"
                "  var uart_save=document.getElementById('uart_save');"
                "  var uart_conn=document.getElementById('uart_conn');"
                "  var uart_clear=document.getElementById('uart_clear');"
                "  var uart_term=document.getElementById('uart_term');"
                "  var uart_es=null;"
                ""
                "  uart_baud.value='%d';"
                "  uart_dbits.value='%d';"
                "  uart_parity.value='%d';"
                "  uart_sbits.value='%d';"
                ""
                "  uart_save.onclick=function(){"
                "    uart_save.disabled=true;"
                "    uart_save.textContent='Saving...';"
                "    fetch('/api/uart/set?baud='+uart_baud.value+'&dbits='+uart_dbits.value+'&parity='+uart_parity.value+'&sbits='+uart_sbits.value,{method:'POST'})"
                "    .then(function(r){if(!r.ok)throw new Error('Save failed');return r.text();})"
                "    .then(function(){uart_save.textContent='Saved';setTimeout(function(){uart_save.textContent='Save';uart_save.disabled=false;},1000);})"
                "    .catch(function(e){alert('Save failed: '+e.message);uart_save.textContent='Save';uart_save.disabled=false;});"
                "  };"
                ""
                "  uart_conn.onclick=function(){"
                "    if(uart_conn.textContent==='Connect'){"
                "      fetch('/api/uart/set?baud='+uart_baud.value+'&dbits='+uart_dbits.value+'&parity='+uart_parity.value+'&sbits='+uart_sbits.value,{method:'POST'})"
                "      .then(function(){return fetch('/api/uart/connect',{method:'POST'});})"
                "      .then(function(){uart_es=new EventSource('/api/uart/stream');uart_es.onmessage=function(e){if(e.data.trim()){uart_term.textContent+=e.data+'\\n';uart_term.scrollTop=uart_term.scrollHeight;}};uart_es.onerror=function(){uart_es.close();uart_es=null;uart_conn.textContent='Connect';uart_conn.style.background='#28a745';};uart_conn.textContent='Disconnect';uart_conn.style.background='#dc3545';})"
                "      .catch(function(e){alert('Connect failed: '+e.message);});"
                "    }else{"
                "      if(uart_es){uart_es.close();uart_es=null;}"
                "      fetch('/api/uart/disconnect',{method:'POST'})"
                "      .then(function(){uart_conn.textContent='Connect';uart_conn.style.background='#28a745';})"
                "      .catch(function(e){alert('Disconnect failed: '+e.message);uart_conn.textContent='Connect';uart_conn.style.background='#28a745';});"
                "    }"
                "  };"
                ""
                "  uart_clear.onclick=function(){uart_term.textContent='';};"
                "})();"
                "</script>";
            
            char *html_buf = malloc(8192);
            if (!html_buf) {
                httpd_resp_send_500(req);
                return ESP_FAIL;
            }
            int n = snprintf(html_buf, 8192, html_template,
                (c.baud_rate==9600)?" selected":"",
                (c.baud_rate==19200)?" selected":"",
                (c.baud_rate==38400)?" selected":"",
                (c.baud_rate==57600)?" selected":"",
                (c.baud_rate==115200)?" selected":"",
                (c.data_bits==5)?" selected":"",
                (c.data_bits==6)?" selected":"",
                (c.data_bits==7)?" selected":"",
                (c.data_bits==8)?" selected":"",
                (c.parity==0)?" selected":"",
                (c.parity==1)?" selected":"",
                (c.parity==2)?" selected":"",
                (c.parity==3)?" selected":"",
                (c.parity==4)?" selected":"",
                (c.stop_bits==1)?" selected":"",
                (c.stop_bits==2)?" selected":"",
                c.baud_rate, c.data_bits, c.parity, c.stop_bits);
            
            if (n < 0 || n >= 8192) {
                free(html_buf);
                return ESP_FAIL;
            }
            httpd_resp_set_type(req, "text/html; charset=utf-8");
            httpd_resp_send(req, html_buf, HTTPD_RESP_USE_STRLEN);
            free(html_buf);
            return ESP_OK;
        }
        httpd_uri_t serial_ui = { .uri = "/serial", .method = HTTP_GET, .handler = uart_ui, .user_ctx = NULL };
        httpd_register_uri_handler(iot_admin_server, &serial_ui);

        // REST endpoints for UART
        esp_err_t api_uart_get(httpd_req_t *req){ if (!require_basic_auth(req)) return ESP_OK; uart_service_cfg_t c; uart_service_get_cfg(&c); char buf[128]; snprintf(buf,sizeof(buf),"{\"baud\":%d,\"dbits\":%d,\"parity\":%d,\"sbits\":%d,\"streaming\":%s}",c.baud_rate,c.data_bits,c.parity,c.stop_bits, uart_service_is_streaming()?"true":"false"); httpd_resp_set_type(req,"application/json; charset=utf-8"); httpd_resp_send(req,buf,HTTPD_RESP_USE_STRLEN); return ESP_OK; }
        esp_err_t api_uart_set(httpd_req_t *req){ if (!require_basic_auth(req)) return ESP_OK; int qlen=httpd_req_get_url_query_len(req)+1; char *q=NULL; if(qlen>1){ q=malloc(qlen); if(q) httpd_req_get_url_query_str(req,q,qlen);} uart_service_cfg_t c; uart_service_get_cfg(&c); char tmp[16]; if(q){ if(httpd_query_key_value(q,"baud",tmp,sizeof(tmp))==ESP_OK) c.baud_rate=atoi(tmp); if(httpd_query_key_value(q,"dbits",tmp,sizeof(tmp))==ESP_OK) c.data_bits=atoi(tmp); if(httpd_query_key_value(q,"parity",tmp,sizeof(tmp))==ESP_OK) c.parity=atoi(tmp); if(httpd_query_key_value(q,"sbits",tmp,sizeof(tmp))==ESP_OK) c.stop_bits=atoi(tmp);} free(q); uart_service_set_cfg(&c); uart_service_apply(); httpd_resp_set_type(req,"text/plain; charset=utf-8"); httpd_resp_send(req,"OK",2); return ESP_OK; }
        esp_err_t api_uart_connect(httpd_req_t *req){ if (!require_basic_auth(req)) return ESP_OK; uart_service_connect(); httpd_resp_set_type(req,"text/plain; charset=utf-8"); httpd_resp_send(req,"OK",2); return ESP_OK; }
        esp_err_t api_uart_disconnect(httpd_req_t *req){ 
            if (!require_basic_auth(req)) return ESP_OK; 
            ESP_LOGI(TAG, "UART disconnect requested");
            uart_service_disconnect(); 
            httpd_resp_set_type(req,"text/plain; charset=utf-8"); 
            httpd_resp_send(req,"OK",2); 
            ESP_LOGI(TAG, "UART disconnect completed");
            return ESP_OK; 
        }
        esp_err_t api_uart_stream(httpd_req_t *req){ if (!require_basic_auth(req)) return ESP_OK; return uart_service_stream(req); }
        
        esp_err_t api_wss_metrics(httpd_req_t *req){
            if (!require_basic_auth(req)) return ESP_OK;
            
            wss_metrics_t metrics;
            wss_service_get_metrics(&metrics);
            
            const char *worker_states[] = {"STOPPED", "STARTING", "RUNNING", "STOPPING"};
            const char *state_str = (metrics.worker_state < 4) ? worker_states[metrics.worker_state] : "UNKNOWN";
            
            char json[512];
            int len = snprintf(json, sizeof(json),
                "{"
                "\"ws_client_count\":%lu,"
                "\"worker_state\":\"%s\","
                "\"bytes_in\":%llu,"
                "\"bytes_out\":%llu,"
                "\"drops\":%lu,"
                "\"heap_free\":%lu,"
                "\"stack_high_watermark\":%lu"
                "}",
                (unsigned long)metrics.ws_client_count,
                state_str,
                (unsigned long long)metrics.bytes_in,
                (unsigned long long)metrics.bytes_out,
                (unsigned long)metrics.drops,
                (unsigned long)metrics.heap_free,
                (unsigned long)metrics.stack_high_watermark);
            
            httpd_resp_set_type(req, "application/json; charset=utf-8");
            httpd_resp_send(req, json, len);
            return ESP_OK;
        }

        httpd_uri_t uget = { .uri="/api/uart", .method=HTTP_GET, .handler=api_uart_get, .user_ctx=NULL }; httpd_register_uri_handler(iot_admin_server, &uget);
        httpd_uri_t uset = { .uri="/api/uart/set*", .method=HTTP_POST, .handler=api_uart_set, .user_ctx=NULL }; httpd_register_uri_handler(iot_admin_server, &uset);
        httpd_uri_t uconn = { .uri="/api/uart/connect", .method=HTTP_POST, .handler=api_uart_connect, .user_ctx=NULL }; httpd_register_uri_handler(iot_admin_server, &uconn);
        httpd_uri_t udisc = { .uri="/api/uart/disconnect", .method=HTTP_POST, .handler=api_uart_disconnect, .user_ctx=NULL }; httpd_register_uri_handler(iot_admin_server, &udisc);
        httpd_uri_t ustream = { .uri="/api/uart/stream", .method=HTTP_GET, .handler=api_uart_stream, .user_ctx=NULL }; httpd_register_uri_handler(iot_admin_server, &ustream);
        
        // WSS metrics endpoint
        httpd_uri_t wss_metrics = { .uri="/api/wss/metrics", .method=HTTP_GET, .handler=api_wss_metrics, .user_ctx=NULL }; httpd_register_uri_handler(iot_admin_server, &wss_metrics);
        
        ESP_LOGI(TAG, "IoT Admin Server started on port %d", config.httpd.server_port);

        // Register WSS if enabled (no Basic Auth on WS handshake)
        wss_service_maybe_register_ws(iot_admin_server, NULL);
        
    // Don't cleanup global certificate data - HTTPS server needs it for the duration of its operation
    // The memory will be cleaned up when the server is stopped
    
    // Clean up the original certificate data from cert_manager since we have our own copies
    // Add delay to ensure HTTP server is fully started before cleanup
    vTaskDelay(pdMS_TO_TICKS(100));
    cert_manager_cleanup(&cert_data);
    
    return ESP_OK;
    }
    
    ESP_LOGE(TAG, "Failed to start IoT Admin Server");
    
    // Cleanup allocated memory
    if (g_cert) {
        free(g_cert);
        g_cert = NULL;
    }
    if (g_key) {
        free(g_key);
        g_key = NULL;
    }
    
    // Cleanup certificates
    cert_manager_cleanup(&cert_data);
    
    return ESP_FAIL;
}

esp_err_t iot_admin_server_stop(void)
{
    if (iot_admin_server != NULL) {
        ESP_LOGI(TAG, "Stopping IoT Admin Server");
        
        // Add delay to ensure all pending operations complete
        vTaskDelay(pdMS_TO_TICKS(200));
        
        // Stop the server
        httpd_ssl_stop(iot_admin_server);
        iot_admin_server = NULL;
        
        // Additional delay before cleanup
        vTaskDelay(pdMS_TO_TICKS(100));
        
        // Clean up global certificate data
        if (g_cert) {
            free(g_cert);
            g_cert = NULL;
        }
        if (g_key) {
            free(g_key);
            g_key = NULL;
        }
        
        return ESP_OK;
    }
    return ESP_FAIL;
}

bool iot_admin_server_is_running(void)
{
    return (iot_admin_server != NULL);
}

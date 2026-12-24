#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>

// ============================================================================
// Configuration (replace before publishing to GitHub)
// ============================================================================
const char* WIFI_SSID       = "YOUR_WIFI_SSID";
const char* WIFI_PASSWORD   = "YOUR_WIFI_PASSWORD";

// Point to your reverse-proxied Ollama endpoint (HTTPS recommended)
const char* OLLAMA_BASE_URL = "https://ollama.example.com";
const char* OLLAMA_API_KEY  = "CHANGE_ME_BEARER_TOKEN";

// Optional shared secret required by browser requests hitting this ESP32 proxy
const char* CLIENT_ACCESS_KEY = "CHANGE_ME_CLIENT_TOKEN";

WebServer server(80);

// Embedded single-file web UI
const char INDEX_HTML[] PROGMEM = R"HTML(
<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8" />
  <meta name="viewport" content="width=device-width, initial-scale=1" />
  <title>Ollama Remote Bridge (ESP32-S3)</title>
  <style>
    :root { color-scheme: dark; font-family: system-ui, sans-serif; }
    body { max-width: 820px; margin: 2rem auto; padding: 0 1rem; background: #0f172a; color: #e2e8f0; }
    .row { display: grid; grid-template-columns: 1fr 1fr; gap: .75rem; margin-bottom: .75rem; }
    input, select, textarea, button { font: inherit; border-radius: 8px; border: 1px solid #334155; background: #1e293b; color: #f8fafc; padding: .6rem .75rem; }
    button { cursor: pointer; background: #2563eb; border-color: #2563eb; font-weight: 600; }
    button.secondary { background: #334155; border-color: #475569; }
    #log { white-space: pre-wrap; background: #020617; border: 1px solid #1e293b; border-radius: 10px; padding: 1rem; min-height: 240px; margin: 1rem 0; line-height: 1.5; }
    .bar { display: flex; gap: .5rem; align-items: center; }
    textarea { width: 100%; box-sizing: border-box; min-height: 80px; }
    small { color: #94a3b8; }
  </style>
</head>
<body>
  <h1>Ollama Remote Bridge</h1>
  <div class="row">
    <input id="accessKey" type="password" placeholder="Bridge access key (Bearer)" />
    <select id="model"><option value="">Select model...</option></select>
  </div>
  <div class="bar" style="margin-bottom:.75rem;">
    <button id="loadModels" class="secondary" type="button">Load models</button>
    <button id="saveKey" class="secondary" type="button">Save key</button>
    <small id="status">Ready.</small>
  </div>
  <div id="log"></div>
  <textarea id="prompt" placeholder="Ask your Ollama instance..."></textarea>
  <div class="bar" style="margin-top:.5rem;">
    <button id="send" type="button">Send</button>
  </div>
<script>
const $ = (id) => document.getElementById(id);
const KEY_STORAGE = "ollama_bridge_key_v1";

function authHeaders() {
  const h = { "Content-Type": "application/json" };
  const k = $("accessKey").value.trim();
  if (k) h["Authorization"] = `Bearer ${k}`;
  return h;
}
function saveKey() {
  localStorage.setItem(KEY_STORAGE, $("accessKey").value.trim());
  $("status").textContent = "Key saved locally.";
}
async function loadModels() {
  saveKey();
  $("status").textContent = "Loading models...";
  const res = await fetch("/api/tags", { headers: authHeaders() });
  if (!res.ok) throw new Error(`HTTP ${res.status}`);
  const data = await res.json();
  const sel = $("model");
  sel.innerHTML = "";
  for (const m of (data.models || [])) {
    const opt = document.createElement("option");
    opt.value = m.name;
    opt.textContent = m.name;
    sel.appendChild(opt);
  }
  $("status").textContent = `Loaded ${sel.options.length} models.`;
}
async function sendPrompt() {
  saveKey();
  const model = $("model").value;
  const prompt = $("prompt").value.trim();
  if (!model || !prompt) return;
  $("log").textContent += `\n\n> ${prompt}\n`;
  $("prompt").value = "";
  $("status").textContent = "Waiting for response...";
  const res = await fetch("/api/generate", {
    method: "POST",
    headers: authHeaders(),
    body: JSON.stringify({ model, prompt, stream: false })
  });
  if (!res.ok) throw new Error(`HTTP ${res.status}`);
  const data = await res.json();
  $("log").textContent += data.response || "";
  $("status").textContent = "Done.";
}
$("saveKey").onclick = saveKey;
$("loadModels").onclick = () => loadModels().catch(e => $("status").textContent = e.message);
$("send").onclick = () => sendPrompt().catch(e => $("status").textContent = e.message);
$("accessKey").value = localStorage.getItem(KEY_STORAGE) || "";
</script>
</body>
</html>
)HTML";

bool isAuthorized() {
  if (String(CLIENT_ACCESS_KEY).length() == 0) return true;
  if (!server.hasHeader("Authorization")) return false;
  String expected = String("Bearer ") + CLIENT_ACCESS_KEY;
  return server.header("Authorization") == expected;
}

void forwardRequest(const char* path, const char* method) {
  if (!isAuthorized()) {
    server.send(401, "application/json", "{\"error\":\"Unauthorized\"}");
    return;
  }

  String url = String(OLLAMA_BASE_URL) + path;
  NetworkClientSecure client;
  client.setInsecure(); // Replace with CA cert bundle in production

  HTTPClient http;
  http.setTimeout(120000);
  if (!http.begin(client, url)) {
    server.send(502, "application/json", "{\"error\":\"Failed to connect to Ollama\"}");
    return;
  }

  http.addHeader("Content-Type", "application/json");
  if (String(OLLAMA_API_KEY).length() > 0) {
    http.addHeader("Authorization", String("Bearer ") + OLLAMA_API_KEY);
  }

  int code = (strcmp(method, "POST") == 0)
    ? http.POST(server.arg("plain"))
    : http.GET();

  if (code > 0) {
    server.send(code, "application/json", http.getString());
  } else {
    server.send(502, "application/json", "{\"error\":\"Upstream request failed\"}");
  }
  http.end();
}

void handleRoot() {
  server.send_P(200, "text/html", INDEX_HTML);
}

void handleTags() {
  forwardRequest("/api/tags", "GET");
}

void handleGenerate() {
  forwardRequest("/api/generate", "POST");
}

void setup() {
  Serial.begin(115200);
  WiFi.setSleep(false);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  int tries = 0;
  while (WiFi.status() != WL_CONNECTED && tries < 40) {
    delay(500);
    Serial.print(".");
    tries++;
  }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) {
    Serial.print("IP: ");
    Serial.println(WiFi.localIP());
  }

  const char* headerKeys[] = {"Authorization"};
  server.collectHeaders(headerKeys, 1);

  server.on("/", HTTP_GET, handleRoot);
  server.on("/api/tags", HTTP_GET, handleTags);
  server.on("/api/generate", HTTP_POST, handleGenerate);
  server.begin();
  Serial.println("OllamaRemoteBridge ready.");
}

void loop() {
  server.handleClient();
}

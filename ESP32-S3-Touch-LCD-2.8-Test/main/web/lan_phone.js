"use strict";

const element = (id) => document.getElementById(id);
const pageSize = 3;
const maximumNodes = 8;
const nodeStorageKey = "gudu-lan-nodes";
const currentAddress = window.location.hostname;
const errors = {
  access_code: "访问码不正确，请查看设备屏幕并重试。",
  bad_clock: "手机时间不在设备支持的范围内。",
  bad_page: "历史页码无效，请刷新后重试。",
  busy: "设备正忙，请稍后重试。",
  device_unavailable: "设备目前无法接受操作，请先处理屏幕上的提示。",
  origin: "请使用设备屏幕上显示的 IP 地址打开本页。",
};
const historyStates = {
  undated: "设备尚未校时，暂时无法按日期查看记录。",
  unavailable: "历史存储暂时不可用。",
  outside_window: "日期已超出设备保留的七日范围。",
  expired: "这一天的记录已过期，请刷新。",
  diagnostic: "设备处于诊断模式，请结束短测后再读取。",
};

let code = "";
let historyBusy = false;
let clockBusy = false;
let historyPage = null;

/**
 * Read an API response from the current device. The access code stays in this page's memory.
 * @param {string} path Device API route.
 * @param {string} bearer Access code, or empty for public status.
 * @param {object|undefined} body Optional clock submission.
 * @returns {Promise<object>} Parsed API response.
 */
async function request(path, bearer = "", body) {
  const headers = {};
  if (bearer) headers.Authorization = `Bearer ${bearer}`;
  if (body !== undefined) headers["Content-Type"] = "application/json";
  const controller = new AbortController();
  const timeout = setTimeout(() => controller.abort(), 4000);
  try {
    const response = await fetch(path, {
      method: body === undefined ? "GET" : "POST",
      body: body === undefined ? undefined : JSON.stringify(body),
      headers,
      credentials: "omit",
      cache: "no-store",
      redirect: "error",
      signal: controller.signal,
    });
    const data = await response.json();
    if (!response.ok) {
      const error = new Error(errors[data.error] || "操作失败，请重试。");
      error.status = response.status;
      throw error;
    }
    return data;
  } finally {
    clearTimeout(timeout);
  }
}

/** Update enabled controls from access, request and pagination state. */
function updateButtons() {
  const dayReady = !!code && !historyBusy && historyPage?.status === "ready";
  element("unlock").querySelector("button").disabled = historyBusy || clockBusy;
  element("send-time").disabled = !code || historyBusy || clockBusy;
  element("reload-history").disabled = !code || historyBusy || clockBusy;
  element("older").disabled = !dayReady || historyPage.day + 1 >= historyPage.days;
  element("newer").disabled = !dayReady || historyPage.day === 0;
  element("previous").disabled = !dayReady || historyPage.first === 0;
  element("next").disabled = !dayReady || historyPage.first + pageSize >= historyPage.detail_count;
}

/**
 * Render the aggregate and detail rows for a day. Use DOM text for device-provided values.
 * @param {object|null} page History data, or null when the session is locked.
 */
function renderHistory(page) {
  historyPage = page;
  const ready = page?.status === "ready";
  const date = element("history-date");
  date.textContent = ready ? page.date : "—";
  date.dateTime = ready ? page.date : "";
  element("history-summary").hidden = !ready;
  element("history-pager").hidden = !ready || page.detail_count <= pageSize;

  const rows = element("history-rows");
  rows.replaceChildren();
  if (ready) {
    element("drink-count").textContent = `${page.count} 次`;
    element("water-total").textContent = page.measured_count ? `${page.total_ml} mL` : "—";
    element("page-number").textContent =
      `${Math.floor(page.first / pageSize) + 1} / ${Math.ceil(page.detail_count / pageSize)}`;
    for (const row of page.rows) {
      const time = document.createElement("time");
      const clock = `${String(row.hour).padStart(2, "0")}:${String(row.minute).padStart(2, "0")}`;
      time.textContent = row.inferred ? `${clock}（推算）` : clock;
      time.dateTime = clock;
      const amount = document.createElement("span");
      amount.textContent = row.amount_ml ? `${row.amount_ml} mL` : "水量未知";
      const item = document.createElement("li");
      item.append(time, amount);
      rows.append(item);
    }
  }
  element("history-status").textContent = !page ? "连接后显示当前设备的记录。" :
    !ready ? historyStates[page.status] || "暂时没有可读取的记录。" :
    page.count === 0 ? "当天暂无记录。" :
    page.count > page.detail_count ? `保留最近 ${page.detail_count} 条明细，更早记录已计入合计。` : "";
  updateButtons();
}

/**
 * Read a history page from the current device.
 * @param {number} day Offset from today.
 * @param {number} first Offset of the first retained row.
 * @param {string} [accessCode] Code to try when unlocking the page.
 */
async function loadHistory(day, first, accessCode = code) {
  if (historyBusy || !accessCode) return;
  historyBusy = true;
  updateButtons();
  element("history-status").textContent = "读取中…";
  try {
    const result = await request(`/api/v1/history?day=${day}&first=${first}`, accessCode);
    code = accessCode;
    element("access-code").value = "";
    element("access-status").textContent = "已连接这台咕嘟。";
    renderHistory(result);
  } catch (error) {
    if (error.status === 401) {
      code = "";
      renderHistory(null);
      element("access-status").textContent = error.message;
    } else {
      element("history-status").textContent = error.status ? error.message : "未能连接设备，请核对 Wi-Fi 和设备地址。";
    }
  } finally {
    historyBusy = false;
    updateButtons();
  }
}

/** Submit the phone's current local calendar, then request physical confirmation. */
async function sendTime() {
  if (!code || clockBusy) return;
  clockBusy = true;
  updateButtons();
  const status = element("clock-status");
  status.textContent = "正在发送手机时间…";
  const now = new Date();
  const local = {
    year: now.getFullYear(),
    month: now.getMonth() + 1,
    day: now.getDate(),
    hour: now.getHours(),
    minute: now.getMinutes(),
    second: now.getSeconds(),
  };
  try {
    await request("/api/v1/clock", code, local);
    status.textContent = "时间已发送。请在这台咕嘟的「设置 → 校时」确认，然后刷新记录。";
  } catch (error) {
    status.textContent = error.status ? error.message : "发送失败，请检查设备是否在线。";
    if (error.status === 401) {
      code = "";
      renderHistory(null);
      element("access-status").textContent = error.message;
    }
  } finally {
    clockBusy = false;
    updateButtons();
  }
}

/**
 * Validate the exact dotted decimal address displayed by the board.
 * @param {string} value Candidate browser destination.
 * @returns {boolean} True for an unambiguous IPv4 address.
 */
function isDeviceAddress(value) {
  const parts = value.split(".");
  return parts.length === 4 &&
    parts.every((part) => /^(0|[1-9][0-9]{0,2})$/.test(part) && Number(part) <= 255);
}

/**
 * Preserve the short list of manually entered nodes in the browser.
 * @param {string[]} list Known node addresses.
 */
function storeNodes(list) {
  try {
    localStorage.setItem(nodeStorageKey, list.join(","));
  } catch {
    // Opening nodes still works when the browser disables local storage.
  }
}

/**
 * Load only IPv4 addresses. The fragment carries the list across device origins.
 * @returns {string[]} Deduplicated list, with this node first.
 */
function knownNodes() {
  let local = "";
  try {
    local = localStorage.getItem(nodeStorageKey) || "";
  } catch {
    // A fragment may still supply previously entered nodes.
  }
  const fragment = new URLSearchParams(window.location.hash.slice(1)).get("nodes") || "";
  const addresses = [currentAddress, ...fragment.split(","), ...local.split(",")];
  return [...new Set(addresses.filter(isDeviceAddress))].slice(0, maximumNodes);
}

/**
 * Open another node in its own origin. Only carry addresses between devices.
 * @param {string} address User-entered IPv4 destination.
 */
function openNode(address) {
  if (!isDeviceAddress(address)) {
    element("node-status").textContent = "请输入设备显示的 IPv4 地址，例如 192.168.1.24。";
    return;
  }
  const list = [address, ...knownNodes().filter((node) => node !== address)].slice(0, maximumNodes);
  storeNodes(list);
  window.location.assign(`http://${address}/#nodes=${list.join(",")}`);
}

element("device-address").textContent = currentAddress;
request("/api/v1/status").then((info) => {
  element("device").textContent = info.device || "咕嘟";
}).catch(() => {
  element("access-status").textContent = "设备暂时不可访问，请核对屏幕上的地址。";
});

const nodes = knownNodes();
storeNodes(nodes);
const select = element("known-node");
for (const node of nodes.filter((address) => address !== currentAddress)) select.add(new Option(node, node));
element("known-node-control").hidden = select.options.length === 0;
element("open-node").addEventListener("click", () => openNode(select.value));
element("add-node").addEventListener("submit", (event) => {
  event.preventDefault();
  openNode(element("node-address").value.trim());
});
element("unlock").addEventListener("submit", (event) => {
  event.preventDefault();
  const requestedCode = element("access-code").value.trim();
  if (requestedCode) void loadHistory(0, 0, requestedCode);
});
element("send-time").addEventListener("click", sendTime);
element("reload-history").addEventListener("click", () => loadHistory(historyPage?.day || 0, 0));
element("older").addEventListener("click", () => loadHistory(historyPage.day + 1, 0));
element("newer").addEventListener("click", () => loadHistory(historyPage.day - 1, 0));
element("previous").addEventListener("click", () => loadHistory(historyPage.day, historyPage.first - pageSize));
element("next").addEventListener("click", () => loadHistory(historyPage.day, historyPage.first + pageSize));

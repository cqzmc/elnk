"use strict";

const elements = Object.fromEntries(
  ["preview", "empty", "editor", "photo", "controls", "style", "fit",
    "crop", "crop-x", "crop-y", "caption", "send", "status", "connection", "region-name",
    "region-controls", "city-query", "city-search", "city-results", "save-region", "region-status", "window-actions"]
    .map(id => [id, document.getElementById(id)])
);
const canvas = elements.preview;
const context = canvas.getContext("2d", { willReadFrequently: true });
let config;
let source;
let frame;
let busy = false;
let savingRegion = false;
let renderPending = false;
let selection = 0;
let cities = [];
const presets = [
  ["重庆", 29.56, 106.55], ["北京", 39.90, 116.40], ["上海", 31.23, 121.47],
  ["广州", 23.13, 113.26], ["深圳", 22.54, 114.06], ["成都", 30.67, 104.07],
  ["杭州", 30.27, 120.16], ["武汉", 30.59, 114.31], ["南京", 32.05, 118.80],
  ["西安", 34.34, 108.94], ["长沙", 28.23, 112.94], ["昆明", 25.04, 102.71],
].map(([name, latitude, longitude]) => ({ name, latitude, longitude }));

function status(message, error = false) {
  elements.status.textContent = message;
  elements.status.dataset.error = String(error);
}

function unhex(hex) {
  if (!/^#[0-9a-f]{6}$/i.test(hex)) throw new Error("相框返回的色板无效。");
  return [1, 3, 5].map(index => parseInt(hex.slice(index, index + 2), 16));
}

function background() {
  context.fillStyle = config.colors.find(color => color.id === 1).hex;
  context.fillRect(0, 0, canvas.width, canvas.height);
}

function drawPhoto() {
  const width = config.width;
  const height = config.photoHeight;
  const covering = elements.fit.value === "cover";
  const scale = (covering ? Math.max : Math.min)(width / source.width, height / source.height);
  const targetWidth = Math.round(source.width * scale);
  const targetHeight = Math.round(source.height * scale);
  const x = covering ? Number(elements["crop-x"].value) / 100 : 0.5;
  const y = covering ? Number(elements["crop-y"].value) / 100 : 0.5;
  background();
  context.save();
  context.beginPath();
  context.rect(0, 0, width, height);
  context.clip();
  context.drawImage(source, (width - targetWidth) * x, (height - targetHeight) * y,
    targetWidth, targetHeight);
  context.restore();
  return context.getImageData(0, 0, width, height);
}

function nearestColor(colors, red, green, blue) {
  let nearest = colors[0];
  let best = Infinity;
  for (const color of colors) {
    const distance = 3 * (color.rgb[0] - red) ** 2
      + 4 * (color.rgb[1] - green) ** 2
      + 2 * (color.rgb[2] - blue) ** 2;
    if (distance < best) {
      nearest = color;
      best = distance;
    }
  }
  return nearest;
}

function quantize(image, colors, style) {
  const { data, width, height } = image;
  const packed = new Uint8Array(width * height / 2);
  const channels = (width + 2) * 3;
  let current = new Float32Array(channels);
  let next = new Float32Array(channels);
  const ordered = [-13, 5, 13, -5];
  const clamp = value => Math.max(0, Math.min(255, value));
  const printed = style === "print";
  const neutral = colors.filter(color => color.id === 0 || color.id === 1);
  const limitRed = style === "natural" && colors.length === 3;

  for (let y = 0; y < height; y++) {
    for (let x = 0; x < width; x++) {
      const pixel = y * width + x;
      const rgba = pixel * 4;
      const errorIndex = (x + 1) * 3;
      const red = data[rgba];
      const green = data[rgba + 1];
      const blue = data[rgba + 2];
      const tone = printed && Math.min(red, green, blue) < 248
        ? ordered[(y & 1) * 2 + (x & 1)] : 0;
      const r = clamp(red + current[errorIndex] + tone);
      const g = clamp(green + current[errorIndex + 1] + tone);
      const b = clamp(blue + current[errorIndex + 2] + tone);
      const redExcess = red - Math.max(green, blue);
      const allowRed = (x + y) % 2 === 0 && red >= 105 && redExcess >= 32 &&
        redExcess * 3 >= red && (green - blue) * 4 <= redExcess;
      const palette = style === "mono" || (limitRed && !allowRed) ? neutral : colors;
      const color = nearestColor(palette, r, g, b);
      const destination = pixel >> 1;
      packed[destination] |= color.id << (x & 1 ? 0 : 4);
      for (let channel = 0; channel < 3; channel++) {
        const value = channel === 0 ? r : channel === 1 ? g : b;
        const error = (value - color.rgb[channel]) * (printed ? 0.58 : 0.94);
        const index = errorIndex + channel;
        current[index + 3] += error * 7 / 16;
        next[index - 3] += error * 3 / 16;
        next[index] += error * 5 / 16;
        next[index + 3] += error / 16;
        data[rgba + channel] = color.rgb[channel];
      }
    }
    [current, next] = [next, current];
    next.fill(0);
  }
  return packed;
}

function packCaption(photo) {
  const { width, height, photoHeight, captionWidth } = config;
  const result = new Uint8Array(width * height / 2);
  result.fill(0x11);
  result.set(photo);

  context.textAlign = "left";
  context.textBaseline = "middle";
  context.fillStyle = config.colors.find(color => color.id === 0).hex;
  context.font = '500 22px "Microsoft YaHei", "PingFang SC", system-ui, sans-serif';
  context.fillText(elements.caption.value.trim(), 18, (photoHeight + height) / 2 + 2, captionWidth - 36);
  const data = context.getImageData(0, photoHeight, captionWidth, height - photoHeight).data;
  for (let y = 0; y < height - photoHeight; y++) {
    for (let x = 0; x < captionWidth; x++) {
      if (data[(y * captionWidth + x) * 4] >= 150) continue;
      const index = ((photoHeight + y) * width + x) >> 1;
      result[index] &= x & 1 ? 0xf0 : 0x0f;
    }
  }
  return result;
}

function previewWeather() {
  const { width, height, photoHeight, weatherIcon, colors } = config;
  const label = config.footer || "WEATHER --";
  context.fillStyle = colors.find(color => color.id === 0).hex;
  context.fillRect(18, photoHeight + 2, width - 36, 1);
  context.textAlign = "right";
  context.textBaseline = "top";
  context.font = "bold 19px monospace";
  context.fillText(label, width - 18, height - 26);
  if (!Array.isArray(weatherIcon)) return;

  context.fillStyle = (colors.find(color => color.id === 2) || colors[0]).hex;
  const left = width - 18 - label.length * 12 - 37;
  for (const [row, bits] of weatherIcon.entries()) {
    for (let column = 0; column < 12; column++) {
      if (bits & (1 << (11 - column))) context.fillRect(left + column * 2, photoHeight + 7 + row * 2, 2, 2);
    }
  }
}

function queueRender() {
  if (!source || renderPending) return;
  renderPending = true;
  elements.send.disabled = true;
  requestAnimationFrame(() => {
    try {
      const image = drawPhoto();
      const photo = quantize(image, config.colors, elements.style.value);
      context.putImageData(image, 0, 0);
      frame = packCaption(photo);
      previewWeather();
      elements.empty.hidden = true;
    } catch {
      frame = undefined;
      status("无法生成预览，请试一张较小的照片。", true);
    } finally {
      renderPending = false;
      elements.send.disabled = !frame || busy || savingRegion || !config.displayAvailable;
    }
  });
}

async function decode(file) {
  if ("createImageBitmap" in window) {
    try {
      return await createImageBitmap(file);
    } catch {
      // Some mobile browsers only support particular formats via the image element.
    }
  }
  const url = URL.createObjectURL(file);
  try {
    const image = new Image();
    image.src = url;
    await image.decode();
    return image;
  } finally {
    URL.revokeObjectURL(url);
  }
}

elements.photo.addEventListener("change", async () => {
  const request = ++selection;
  const file = elements.photo.files[0];
  if (!file) return;
  source?.close?.();
  source = undefined;
  frame = undefined;
  elements.controls.disabled = true;
  elements.empty.hidden = false;
  background();
  if (file.size > 24 * 1024 * 1024) {
    status("请选择 24 MB 以内的照片。", true);
    return;
  }
  try {
    const image = await decode(file);
    if (request !== selection) {
      image.close?.();
      return;
    }
    if (!image.width || !image.height || image.width * image.height > 32_000_000) {
      image.close?.();
      status("照片尺寸过大，请从相册导出一张较小的照片。", true);
      return;
    }
    source = image;
    elements.controls.disabled = false;
    elements.crop.hidden = elements.fit.value !== "cover";
    status(config.displayAvailable
      ? "预览满意后，点击「显示这张」。"
      : "可以预览。相框的面板驱动尚未启用。");
    queueRender();
  } catch {
    if (request === selection) status("浏览器无法打开这张照片。请试用 JPG、PNG 或 WebP。", true);
  }
});

elements.fit.addEventListener("change", () => {
  elements.crop.hidden = elements.fit.value !== "cover";
  queueRender();
});
elements.style.addEventListener("change", queueRender);
try {
  elements.caption.value = localStorage.getItem("elnk-caption") || "";
} catch {
  // Some browser privacy modes deny access to persistent storage.
}
elements.caption.addEventListener("input", () => {
  try {
    localStorage.setItem("elnk-caption", elements.caption.value);
  } catch {
    // The current caption can still be sent with this photo.
  }
  queueRender();
});
elements["crop-x"].addEventListener("input", queueRender);
elements["crop-y"].addEventListener("input", queueRender);

function showCities(results) {
  cities = results;
  elements["city-results"].replaceChildren(...cities.map((city, index) => {
    const current = config.region;
    const selected = current.name === city.name && current.latitude === city.latitude &&
      current.longitude === city.longitude;
    return new Option(city.display || city.name, index, selected, selected);
  }));
}

async function searchCities() {
  const query = elements["city-query"].value.trim();
  if (!config || !query) return;
  elements["city-search"].disabled = true;
  const local = presets.filter(city => city.name.includes(query));
  if (local.length) {
    showCities(local);
    elements["region-status"].textContent = "请选择地区并保存。";
    elements["city-search"].disabled = false;
    return;
  }
  try {
    const response = await fetch("https://geocoding-api.open-meteo.com/v1/search?" +
      new URLSearchParams({ name: query, count: "8", language: "zh", format: "json" }),
      { signal: AbortSignal.timeout(5000) });
    if (!response.ok) throw new Error();
    const { results = [] } = await response.json();
    const found = results.filter(city => Number.isFinite(city.latitude) && Number.isFinite(city.longitude) &&
      typeof city.name === "string" && new TextEncoder().encode(city.name).length < 48)
      .map(({ name, latitude, longitude, admin1 }) => ({
        name, latitude, longitude, display: admin1 && admin1 !== name ? `${name} · ${admin1}` : name
      }));
    if (found.length) showCities(found);
    elements["region-status"].textContent = found.length ? "请选择地区并保存。" : "未找到该地区。";
  } catch {
    elements["region-status"].textContent = "城市搜索暂不可用。可选择下方已有地区。";
  } finally {
    elements["city-search"].disabled = false;
  }
}

elements["city-search"].addEventListener("click", searchCities);
elements["city-query"].addEventListener("keydown", event => {
  if (event.key === "Enter") {
    event.preventDefault();
    searchCities();
  }
});
elements["save-region"].addEventListener("click", async () => {
  const city = cities[Number(elements["city-results"].value)];
  if (!city || busy || savingRegion) return;
  savingRegion = true;
  elements["region-controls"].disabled = true;
  elements.send.disabled = true;
  elements["region-status"].textContent = "正在更新天气地区…";
  try {
    const { name, latitude, longitude } = city;
    const response = await fetch("/api/region", {
      method: "POST",
      headers: { "Content-Type": "application/json", "X-Session-Token": config.token },
      body: JSON.stringify({ name, latitude, longitude })
    });
    if (!response.ok) throw new Error();
    let updated = await response.json();
    for (let attempt = 0; updated.weatherUpdating && attempt < 15; attempt++) {
      await new Promise(resolve => setTimeout(resolve, 650));
      const refresh = await fetch("/api/config", { cache: "no-store" });
      if (!refresh.ok) break;
      updated = await refresh.json();
    }
    Object.assign(config, { region: updated.region, footer: updated.footer, weatherIcon: updated.weatherIcon });
    elements["region-name"].textContent = config.region.name;
    elements["region-status"].textContent = config.footer
      ? "已保存地区。" : "已保存地区，天气会在成功联网后更新。";
    queueRender();
  } catch {
    elements["region-status"].textContent = "保存失败，请确认相框仍处于唤醒状态。";
  } finally {
    savingRegion = false;
    elements["region-controls"].disabled = false;
    elements.send.disabled = !frame || !config.displayAvailable || renderPending;
  }
});

function crc32(data) {
  let value = -1;
  for (const byte of data) {
    value ^= byte;
    for (let bit = 0; bit < 8; bit++) value = (value >>> 1) ^ (-(value & 1) & 0xedb88320);
  }
  return ((value ^ -1) >>> 0).toString(16).padStart(8, "0");
}

async function displayResult() {
  const updates = { queued: "已接收，等待刷屏。", drawing: "相框正在刷屏，彩色刷屏需要一点时间。" };
  for (let attempt = 0; attempt < 65; attempt++) {
    await new Promise(resolve => setTimeout(resolve, 1500));
    const response = await fetch("/api/status", { cache: "no-store" });
    if (!response.ok) throw new Error("暂时无法查询结果，请看相框是否已显示。");
    const result = await response.json();
    if (result.state === "shown") {
      status("已显示。相框即将休眠。");
      elements.connection.textContent = "即将休眠";
      return;
    }
    if (result.state === "error") throw new Error("相框刷屏失败，原照片仍保存在手机里。");
    if (updates[result.state]) status(updates[result.state]);
  }
  throw new Error("暂未收到刷屏结果，请查看相框。");
}

elements.editor.addEventListener("submit", async event => {
  event.preventDefault();
  if (busy || savingRegion || !frame || renderPending || !config.displayAvailable) return;
  busy = true;
  elements.controls.disabled = true;
  elements["region-controls"].disabled = true;
  elements.photo.disabled = true;
  status("正在发送照片…");
  let shown = false;
  try {
    const response = await fetch("/api/frame", {
      method: "POST",
      headers: {
        "Content-Type": "application/octet-stream",
        "X-Session-Token": config.token,
        "X-Frame-CRC32": crc32(frame)
      },
      body: frame
    });
    if (!response.ok) {
      if (response.status === 409) throw new Error("相框正忙，稍后再试。");
      throw new Error("相框未接收照片，请确认上传窗口仍然开放。");
    }
    status("已接收，等待刷屏。");
    await displayResult();
    shown = true;
  } catch (error) {
    status(error instanceof TypeError ? "连接断开，请重新唤醒相框后扫码。" : error.message, true);
  } finally {
    busy = false;
    elements.photo.disabled = shown;
    elements.controls.disabled = shown;
    elements["region-controls"].disabled = shown;
    elements.send.disabled = shown || !config.displayAvailable;
    elements["window-actions"].disabled = shown;
  }
});

elements["window-actions"].addEventListener("click", async event => {
  const action = event.target.dataset.window;
  if (!action || !config || busy || savingRegion) return;
  busy = true;
  elements["window-actions"].disabled = true;
  try {
    const response = await fetch("/api/window", {
      method: "POST",
      headers: { "X-Session-Token": config.token, "X-Frame-Action": action },
    });
    if (!response.ok) throw new Error("相框正忙或已休眠，请稍后重试。");
    elements.controls.disabled = true;
    elements.photo.disabled = true;
    elements["region-controls"].disabled = true;
    const setup = action === "wifi";
    elements.connection.textContent = setup ? "正在配网" : "即将休眠";
    status(setup
      ? "等相框显示 WI-FI SETUP。手机连接 ELNK-SETUP，密码和配网页地址见屏幕。"
      : "相框正在恢复照片，刷屏完成后会关闭 Wi-Fi。");
  } catch (error) {
    busy = false;
    elements["window-actions"].disabled = false;
    status(error instanceof TypeError ? "连接断开，请重新唤醒相框后扫码。" : error.message, true);
  }
});

async function connect() {
  try {
    const response = await fetch("/api/config", { cache: "no-store" });
    if (!response.ok) throw new Error();
    const device = await response.json();
    const { width, height, photoHeight, captionWidth, colors } = device;
    if (!Number.isInteger(width) || width < 128 || width > 1600 || width % 2 ||
        !Number.isInteger(height) || height > 1600 ||
        !Number.isInteger(photoHeight) || photoHeight < 100 || photoHeight >= height ||
        !Number.isInteger(captionWidth) || captionWidth < 64 || captionWidth >= width || captionWidth % 2 ||
        !Array.isArray(colors) || !colors.some(color => color.id === 0) ||
        !colors.some(color => color.id === 1) || new Set(colors.map(color => color.id)).size !== colors.length ||
        !colors.every(color => Number.isInteger(color.id) && color.id >= 0 && color.id < 16)) {
      throw new Error();
    }
    config = { ...device, region: device.region || presets[0],
      colors: colors.map(color => ({ ...color, rgb: unhex(color.hex) })) };
    canvas.width = width;
    canvas.height = height;
    context.imageSmoothingQuality = "high";
    background();
    elements.connection.textContent = device.displayAvailable ? "相框已唤醒" : "仅预览";
    elements.connection.dataset.state = "ready";
    elements.photo.disabled = false;
    elements["region-name"].textContent = config.region.name;
    const matches = presets.some(city => city.name === config.region.name &&
      city.latitude === config.region.latitude && city.longitude === config.region.longitude);
    showCities(matches ? presets : [config.region, ...presets]);
    elements["region-controls"].disabled = !device.displayAvailable;
    elements["window-actions"].disabled = false;
  } catch {
    elements.connection.textContent = "相框未连接";
    elements.connection.dataset.state = "offline";
    status("请先唤醒相框，在同一个 Wi-Fi 下重新扫码。", true);
  }
}

connect();

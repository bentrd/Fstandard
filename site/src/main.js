import "./style.css";
import { recordedBenchmarks } from "./recorded-benchmarks.js";

const byId = (id) => document.getElementById(id);
const ui = {
  form: byId("benchmark-form"),
  file: byId("source-file"),
  drop: byId("drop-zone"),
  dropTitle: byId("drop-title"),
  dropHint: byId("drop-hint"),
  videoInput: byId("video-input"),
  inputMode: byId("input-mode"),
  videoStatus: byId("video-status"),
  frameSettings: byId("frame-settings"),
  frameCount: byId("frame-count"),
  width: byId("frame-width"),
  height: byId("frame-height"),
  methods: byId("method-list"),
  selectMethods: byId("select-methods"),
  inputError: byId("input-error"),
  run: byId("run-button"),
  runLabel: byId("run-label"),
  cancel: byId("cancel-button"),
  sort: byId("sort-results"),
  resultsHelp: byId("results-help"),
  loadBenchmark: byId("load-benchmark"),
  savedBenchmark: byId("saved-benchmark"),
  benchmarkPreset: byId("benchmark-preset"),
  benchmarkMethod: byId("benchmark-method"),
  benchmarkSource: byId("benchmark-source"),
  original: byId("original-summary"),
  originalName: byId("original-name"),
  originalSize: byId("original-size"),
  context: byId("run-context"),
  status: byId("run-status"),
  errors: byId("benchmark-errors"),
  empty: byId("empty-results"),
  emptyTitle: byId("empty-title"),
  emptyHint: byId("empty-hint"),
  results: byId("results-view"),
  resultsBody: byId("results-body"),
};

const integer = new Intl.NumberFormat("en-US");
const decimal = new Intl.NumberFormat("en-US", { maximumFractionDigits: 2 });
const oneDecimal = new Intl.NumberFormat("en-US", { maximumFractionDigits: 1 });
const mib = 1024 ** 2;
const maxVideoFileBytes = 256 * mib;

let worker = null;
let methodsReady = false;
let file = null;
let sourceFile = null;
let videoSample = null;
let videoRequest = null;
let preparationNumber = 0;
let benchmark = null;
let activeRun = null;
let runNumber = 0;
let workerWarnings = [];
const methods = new Map();
const preferences = new Map();
const results = new Map();

function node(tag, className, value) {
  const element = document.createElement(tag);
  if (className) element.className = className;
  if (value !== undefined) element.textContent = value;
  return element;
}

function setMessage(element, message) {
  element.textContent = message;
  element.hidden = !message;
}

function bytes(value) {
  return `${integer.format(value)} B`;
}

function settings() {
  const frameCount = ui.frameCount.value ? Number(ui.frameCount.value) : null;
  const width = ui.width.value ? Number(ui.width.value) : null;
  const height = ui.height.value ? Number(ui.height.value) : null;
  const fields = [ui.frameCount, ui.width, ui.height];
  const invalid = fields.find((field) => field.validity.badInput);
  let issue = invalid ? { field: invalid, message: "Enter a whole number." } : null;

  if (!issue && frameCount !== null) {
    if (!Number.isSafeInteger(frameCount) || frameCount < 2) {
      issue = { field: ui.frameCount, message: "Frame count must be a whole number of at least 2." };
    } else if (file && (file.size === 0 || file.size % frameCount !== 0)) {
      issue = { field: ui.frameCount, message: "Frame count must divide the file into equal, nonempty frames." };
    }
  }

  if (!issue && (width !== null || height !== null)) {
    const even = (number) => Number.isSafeInteger(number) && number >= 2 && number % 2 === 0;
    if (!even(width) || !even(height)) {
      issue = { field: even(width) ? ui.height : ui.width, message: "Enter an even width and height of at least 2." };
    } else if (frameCount === null) {
      issue = { field: ui.frameCount, message: "Enter the frame count when using raw YUV420P dimensions." };
    } else if (file && width * height * 3 / 2 !== file.size / frameCount) {
      issue = { field: ui.width, message: "The YUV420P dimensions and frame count must match the file size." };
    }
  }

  return { frameCount, width, height, issue };
}

function requirement(method, input) {
  if (method.requiresGeometry && (input.issue || input.width === null || input.height === null)) {
    return "Needs raw YUV420p with frame count, width, and height.";
  }
  if (method.requiresFrames && (input.issue || input.frameCount === null)) {
    return "Needs a valid frame count.";
  }
  return "";
}

function syncControls() {
  const input = settings();
  const locked = activeRun !== null || videoRequest !== null;
  const sampled = videoSample !== null && file === videoSample.file;
  const fields = [ui.frameCount, ui.width, ui.height];
  let anyApplicable = false;
  let anySelected = false;
  let allSelected = true;

  ui.drop.disabled = locked;
  ui.file.disabled = locked;
  ui.loadBenchmark.disabled = locked;
  ui.inputMode.disabled = activeRun !== null;
  ui.frameSettings.hidden = sampled || videoRequest !== null;
  for (const field of fields) {
    field.disabled = locked || sampled;
    field.setAttribute("aria-invalid", String(input.issue?.field === field));
  }
  setMessage(ui.inputError, input.issue?.message ?? "");

  for (const { definition, checkbox, detail } of methods.values()) {
    const reason = requirement(definition, input);
    checkbox.disabled = locked || !methodsReady || Boolean(reason);
    checkbox.checked = !reason && (preferences.get(definition.id) ?? true);
    const description = definition.description?.replace(/\s+No frame or image structure required\.$/, "");
    detail.textContent = reason || description;
    detail.hidden = !detail.textContent;
    if (!reason) {
      anyApplicable = true;
      anySelected ||= checkbox.checked;
      allSelected &&= checkbox.checked;
    }
  }

  ui.selectMethods.disabled = locked || !methodsReady || !anyApplicable;
  ui.selectMethods.textContent = allSelected && anyApplicable ? "Clear selection" : "Select all";
  ui.run.disabled = locked || !file || !methodsReady || !anySelected || Boolean(input.issue);
  ui.runLabel.textContent = locked ? "Running…" : "Run benchmark";
  ui.cancel.hidden = !locked;
}

function buildMethods(definitions) {
  methods.clear();
  ui.methods.replaceChildren();
  for (const definition of definitions) {
    const row = node("label", "method-option");
    const checkbox = node("input");
    checkbox.type = "checkbox";
    checkbox.name = "algorithm";
    checkbox.value = definition.id;
    const content = node("span");
    const detail = node("span", "method-description");
    content.append(node("strong", "method-name", definition.label), detail);
    row.append(checkbox, content);
    ui.methods.append(row);
    methods.set(definition.id, { definition, checkbox, detail });
  }
  if (methods.size === 0) ui.methods.append(node("p", "field-help", "No codecs are available in this browser."));
  syncControls();
}

function titleFor(id) {
  return methods.get(id)?.definition.label ?? id;
}

function resetResults() {
  results.clear();
  ui.errors.replaceChildren();
  ui.errors.hidden = true;
  if (!benchmark) for (const warning of workerWarnings) addError(warning);
  setMessage(ui.context, "");
  setMessage(ui.status, "");
  ui.emptyTitle.textContent = "No results yet";
  ui.emptyHint.textContent = "Choose a file and run the benchmark to compare algorithms.";
  renderResults();
}

function setOriginal(name, size) {
  ui.originalName.textContent = name;
  ui.originalName.title = name;
  ui.originalSize.textContent = bytes(size);
  ui.original.hidden = false;
}

function showBrowserResults() {
  benchmark = null;
  ui.savedBenchmark.hidden = true;
  ui.resultsHelp.textContent = "Median times from your browser";
  setOriginal(file.name, file.size);
}

function loadBenchmark() {
  benchmark = recordedBenchmarks[Number(ui.benchmarkPreset.value)];
  resetResults();
  ui.savedBenchmark.hidden = false;
  ui.resultsHelp.textContent = `Recorded native results · ${benchmark.cpu}`;
  ui.benchmarkMethod.textContent = benchmark.methodology;
  ui.benchmarkSource.href = benchmark.source;
  setOriginal(benchmark.name, benchmark.rawBytes);
  if (benchmark.frames) {
    setMessage(ui.context, `${integer.format(benchmark.frames)} frames · ${benchmark.width} × ${benchmark.height} YUV420p`);
  }
  for (const row of benchmark.rows) results.set(row.id, row);
  renderResults();
}

function useInput(nextFile, video = null) {
  file = nextFile;
  ui.frameCount.value = video?.frameCount ?? "";
  ui.width.value = video?.width ?? "";
  ui.height.value = video?.height ?? "";
  showBrowserResults();
  resetResults();
  ui.emptyHint.textContent = "Run the benchmark to compare the selected algorithms.";
  syncControls();
}

function showVideoSample() {
  useInput(videoSample.file, videoSample);
  const { frameCount, width, height } = videoSample;
  setMessage(ui.videoStatus, `First ${integer.format(frameCount)} frames · ${width} × ${height} YUV420p`);
}

function videoFailed(message) {
  videoRequest = null;
  ui.inputMode.querySelector('[value="original"]').checked = true;
  useInput(sourceFile);
  setMessage(ui.videoStatus, `${message} You can compare the original file bytes.`);
}

async function chooseInput() {
  if (ui.inputMode.querySelector(":checked").value === "original") {
    if (videoRequest) {
      videoRequest = null;
      worker?.terminate();
      startWorker();
    }
    setMessage(ui.videoStatus, "");
    useInput(sourceFile);
    return;
  }
  if (videoSample) {
    showVideoSample();
    return;
  }
  if (sourceFile.size > maxVideoFileBytes) {
    videoFailed("Video sampling accepts files up to 256 MiB.");
    return;
  }

  const currentWorker = worker;
  if (!currentWorker) {
    videoFailed("The video worker is unavailable.");
    return;
  }
  const request = { id: ++preparationNumber };
  videoRequest = request;
  setMessage(ui.videoStatus, "Decoding a video sample…");
  syncControls();
  try {
    const source = await sourceFile.arrayBuffer();
    if (videoRequest !== request || worker !== currentWorker) return;
    currentWorker.postMessage({ type: "prepare_video", preparationId: request.id, source }, [source]);
  } catch (error) {
    if (videoRequest === request) videoFailed(`Could not read the video. ${error.message}`);
  }
}

function selectFile(nextFile) {
  if (!nextFile || activeRun || videoRequest) return;
  sourceFile = nextFile;
  videoSample = null;
  ui.dropTitle.textContent = nextFile.name;
  ui.dropHint.textContent = `${bytes(nextFile.size)} · Choose another file`;
  setMessage(ui.videoStatus, "");
  const video = nextFile.type.startsWith("video/") || /\.(mp4|mov|m4v|webm|mkv|avi|3gp|3g2|ts|m2ts|mts|ogv)$/i.test(nextFile.name);
  ui.videoInput.hidden = !video;
  ui.inputMode.querySelector(video ? '[value="frames"]' : '[value="original"]').checked = true;
  useInput(nextFile);
  if (video) chooseInput();
}

function addError(message) {
  ui.errors.append(node("li", "", message));
  ui.errors.hidden = false;
}

function announce(message, state) {
  ui.status.dataset.state = state;
  setMessage(ui.status, message);
}

function time(value) {
  if (!Number.isFinite(value)) return "—";
  return value < 0.01 ? "<0.01 ms" : `${decimal.format(value)} ms`;
}

function speed(milliseconds) {
  const rawBytes = benchmark?.rawBytes ?? file?.size;
  if (!rawBytes || !Number.isFinite(milliseconds) || milliseconds <= 0) return "—";
  return `${oneDecimal.format(rawBytes / mib / (milliseconds / 1000))} MiB/s`;
}

function metric(kind, caption, value, detail) {
  const cell = node("td", `result-${kind}`);
  const label = node("span", "mobile-caption", caption);
  label.setAttribute("aria-hidden", "true");
  cell.append(label, node("span", "measure", value));
  if (detail) cell.append(node("span", "measure-detail", detail));
  return cell;
}

function download(result) {
  const fallback = `.${result.id}.bin`;
  let suffix = typeof result.filename === "string" && /^\.[\w.\-]+$/.test(result.filename)
    ? result.filename : fallback;
  if (suffix === ".mkv") suffix = `.${result.id.replace("_lossless", "")}.mkv`;
  if (suffix === ".zst" && result.id === "xor_zstd") suffix = ".xor.zst";
  const fileName = `${file.name}${suffix}`;
  const objectUrl = URL.createObjectURL(new Blob([result.compressed], { type: "application/octet-stream" }));
  const anchor = node("a");
  anchor.href = objectUrl;
  anchor.download = fileName;
  anchor.hidden = true;
  document.body.append(anchor);
  anchor.click();
  anchor.remove();
  window.setTimeout(() => URL.revokeObjectURL(objectUrl), 15000);
}

function resultRow(result, position) {
  const row = node("tr");
  const methodCell = node("td", "result-method");
  const algorithm = node("div", "row-algorithm");
  const rank = node("span", "rank-number", String(position));
  rank.setAttribute("aria-label", `Rank ${position}`);
  const name = node("div");
  const verification = node("span", "verification", result.verified ? "Verified" : "Unverified");
  verification.dataset.verified = String(result.verified);
  name.append(node("span", "row-name", result.label ?? titleFor(result.id)), verification);
  if (result.mode) name.append(node("p", "row-mode", result.mode));
  algorithm.append(rank, name);
  methodCell.append(algorithm);

  const rawBytes = benchmark?.rawBytes ?? file?.size;
  const percent = rawBytes ? result.packedBytes / rawBytes * 100 : null;
  const ratio = percent === null ? "" : `${percent < 0.1 ? "<0.1" : oneDecimal.format(percent)}% of original`;
  const actions = node("td", "result-action");
  if (result.verified === true && result.compressed instanceof ArrayBuffer) {
    const button = node("button", "download-button", "Download");
    button.type = "button";
    button.setAttribute("aria-label", `Download verified ${result.label ?? titleFor(result.id)} file`);
    button.addEventListener("click", () => download(result));
    actions.append(button);
  }

  row.append(
    methodCell,
    metric("size", "Packed size", bytes(result.packedBytes), ratio),
    metric("encode", "Encode", time(result.encodeMs), speed(result.encodeMs)),
    metric("decode", "Decode", time(result.decodeMs), speed(result.decodeMs)),
    actions,
  );
  return row;
}

function renderResults() {
  const key = ui.sort.querySelector(":checked").value;
  const value = (row) => Number.isFinite(row[key]) ? row[key] : Infinity;
  const sorted = [...results.values()].sort((first, second) =>
    value(first) - value(second) || first.packedBytes - second.packedBytes || first.id.localeCompare(second.id));
  ui.resultsBody.replaceChildren(...sorted.map((result, index) => resultRow(result, index + 1)));
  ui.results.hidden = sorted.length === 0;
  ui.empty.hidden = sorted.length > 0;
  for (const heading of ui.results.querySelectorAll("[data-sort]")) {
    if (heading.dataset.sort === key) heading.setAttribute("aria-sort", "ascending");
    else heading.removeAttribute("aria-sort");
  }
}

function startWorker() {
  methodsReady = false;
  try {
    worker = new Worker(new URL("./benchmark-worker.js", import.meta.url), { type: "module" });
  } catch (error) {
    addError(`Could not start the benchmark worker. ${error.message}`);
    syncControls();
    return;
  }
  const currentWorker = worker;

  currentWorker.addEventListener("message", ({ data }) => {
    if (worker !== currentWorker) return;
    if (data.type === "video_ready" || data.type === "video_error") {
      if (videoRequest?.id !== data.preparationId) return;
      if (data.type === "video_error" || data.frameCount < 2) {
        videoFailed(data.message ?? "A frame comparison needs at least two decoded frames.");
        return;
      }
      videoRequest = null;
      const { source, width, height, frameCount } = data;
      const name = sourceFile.name.replace(/\.[^.]+$/, "");
      videoSample = { file: new File([source], `${name}.yuv`), width, height, frameCount };
      showVideoSample();
      return;
    }
    if (data.type === "ready") {
      methodsReady = true;
      buildMethods(data.algorithms);
      workerWarnings = data.warnings ?? [];
      if (!benchmark) for (const warning of workerWarnings) addError(warning);
      return;
    }
    if (data.type === "error" && data.runId === undefined) {
      addError(data.message);
      return;
    }
    if (!activeRun || data.runId !== activeRun.id) return;

    switch (data.type) {
      case "progress":
        announce(`Running ${titleFor(data.algorithmId)} · ${activeRun.finished + 1} of ${activeRun.total}`, "running");
        break;
      case "result":
        activeRun.finished += 1;
        results.set(data.result.id, data.result);
        renderResults();
        break;
      case "error":
        activeRun.finished += 1;
        addError(data.algorithmId ? `${titleFor(data.algorithmId)}: ${data.message}` : data.message);
        break;
      case "done": {
        const total = activeRun.total;
        activeRun = null;
        const verified = [...results.values()].filter((result) => result.verified).length;
        announce(`${verified} of ${total} results verified`, verified === total ? "complete" : "idle");
        if (!results.size) {
          ui.emptyTitle.textContent = "No verified results";
          ui.emptyHint.textContent = "Review the errors above and run again.";
        }
        syncControls();
        break;
      }
    }
  });

  currentWorker.addEventListener("error", (event) => {
    if (worker !== currentWorker) return;
    event.preventDefault();
    currentWorker.terminate();
    worker = null;
    methodsReady = false;
    if (videoRequest) videoFailed("The video worker stopped while decoding the sample.");
    const interrupted = activeRun !== null;
    activeRun = null;
    addError(event.message || "The benchmark worker stopped unexpectedly.");
    announce("Benchmark stopped", "idle");
    if (interrupted) startWorker();
    else ui.methods.replaceChildren(node("p", "field-help", "Could not load codecs."));
    syncControls();
  });
  syncControls();
}

async function begin(event) {
  event.preventDefault();
  const input = settings();
  if (input.issue) {
    syncControls();
    input.issue.field.focus();
    return;
  }
  if (ui.run.disabled) return;
  const algorithmIds = [...methods.values()].filter(({ checkbox }) => checkbox.checked && !checkbox.disabled)
    .map(({ definition }) => definition.id);
  if (!algorithmIds.length || !file) return;

  showBrowserResults();
  resetResults();
  const run = { id: ++runNumber, total: algorithmIds.length, finished: 0 };
  activeRun = run;
  const { frameCount, width, height } = input;
  const geometry = width === null ? "" : ` · ${width} × ${height} YUV420P`;
  setMessage(ui.context, frameCount === null ? "" : `${integer.format(frameCount)} frames${geometry}`);
  ui.emptyTitle.textContent = "Benchmark in progress";
  ui.emptyHint.textContent = "Results appear as each algorithm completes.";
  announce("Reading file…", "running");
  syncControls();

  try {
    const source = await file.arrayBuffer();
    if (activeRun !== run) return;
    worker.postMessage({ type: "run", runId: run.id, source, options: { frameCount, width, height, algorithmIds } }, [source]);
  } catch (error) {
    if (activeRun !== run) return;
    activeRun = null;
    addError(`Could not start the benchmark. ${error.message}`);
    announce("Benchmark stopped", "idle");
    ui.emptyTitle.textContent = "No verified results";
    ui.emptyHint.textContent = "Review the error above and run again.";
    syncControls();
  }
}

ui.drop.addEventListener("click", () => ui.file.click());
ui.file.addEventListener("change", () => {
  selectFile(ui.file.files?.[0]);
  ui.file.value = "";
});
ui.inputMode.addEventListener("change", chooseInput);

function fileDrag(event) {
  return Array.from(event.dataTransfer?.types ?? []).includes("Files");
}

ui.drop.addEventListener("dragover", (event) => {
  if (!fileDrag(event)) return;
  ui.drop.dataset.active = String(!activeRun && !videoRequest);
});
ui.drop.addEventListener("dragleave", (event) => {
  if (!(event.relatedTarget instanceof Node) || !ui.drop.contains(event.relatedTarget)) {
    ui.drop.dataset.active = "false";
  }
});
window.addEventListener("dragover", (event) => {
  if (!fileDrag(event)) return;
  event.preventDefault();
  event.dataTransfer.dropEffect = activeRun ? "none" : "copy";
});
window.addEventListener("drop", (event) => {
  if (!fileDrag(event)) return;
  event.preventDefault();
  ui.drop.dataset.active = "false";
  const dropped = event.dataTransfer.files;
  if (!activeRun && !videoRequest && dropped.length > 1) {
    addError("Choose or drop one file at a time.");
  } else {
    selectFile(dropped[0]);
  }
});

for (const field of [ui.frameCount, ui.width, ui.height]) field.addEventListener("input", syncControls);
ui.methods.addEventListener("change", (event) => {
  const checkbox = event.target;
  if (!methods.has(checkbox.value)) return;
  preferences.set(checkbox.value, checkbox.checked);
  syncControls();
});
ui.selectMethods.addEventListener("click", () => {
  const available = [...methods.values()].filter(({ checkbox }) => !checkbox.disabled);
  const activate = available.some(({ checkbox }) => !checkbox.checked);
  for (const { definition } of available) preferences.set(definition.id, activate);
  syncControls();
});
ui.sort.addEventListener("change", renderResults);
recordedBenchmarks.forEach((preset, index) => {
  const option = node("option", "", preset.name);
  option.value = String(index);
  ui.benchmarkPreset.append(option);
});
ui.loadBenchmark.addEventListener("click", () => {
  loadBenchmark();
  ui.benchmarkPreset.focus();
});
ui.benchmarkPreset.addEventListener("change", loadBenchmark);
ui.form.addEventListener("submit", begin);
ui.cancel.addEventListener("click", () => {
  if (!activeRun) return;
  activeRun = null;
  worker.terminate();
  announce("Benchmark canceled", "idle");
  if (!results.size) {
    ui.emptyTitle.textContent = "No results yet";
    ui.emptyHint.textContent = "Run again to compare the selected algorithms.";
  }
  startWorker();
});

startWorker();

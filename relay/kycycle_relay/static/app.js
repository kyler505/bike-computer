(() => {
  "use strict";

  const $ = (selector, root = document) => root.querySelector(selector);
  const $$ = (selector, root = document) => Array.from(root.querySelectorAll(selector));
  const TOKEN_KEY = "kycycle-relay-token";

  const state = {
    status: null,
    rides: [],
    selectedId: null,
    filter: "all",
    selectedFiles: [],
    uploadBusy: false,
    syncBusy: false,
    loading: true,
    authNeeded: false,
    token: readStoredToken(),
  };

  const uploads = {
    dropzone: $("#dropzone"),
    fileInput: $("#file-input"),
    selected: $("#selected-files"),
    count: $("#upload-count"),
    uploadButton: $("#upload-button"),
    clearButton: $("#clear-files"),
    feedback: $("#upload-feedback"),
  };

  function readStoredToken() {
    try {
      return localStorage.getItem(TOKEN_KEY) || "";
    } catch {
      return "";
    }
  }

  function storeToken(token) {
    state.token = token;
    try {
      if (token) localStorage.setItem(TOKEN_KEY, token);
      else localStorage.removeItem(TOKEN_KEY);
    } catch {
      // Storage can be unavailable in private browsing; keep the in-memory token.
    }
  }

  function escapeHtml(value) {
    return String(value ?? "").replace(/[&<>"']/g, (character) => ({
      "&": "&amp;",
      "<": "&lt;",
      ">": "&gt;",
      '"': "&quot;",
      "'": "&#39;",
    })[character]);
  }

  function formatBytes(bytes) {
    const size = Number(bytes) || 0;
    if (size < 1024) return `${size} B`;
    if (size < 1024 * 1024) return `${(size / 1024).toFixed(1)} KB`;
    return `${(size / (1024 * 1024)).toFixed(1)} MB`;
  }

  function formatDate(value) {
    if (!value) return "Not recorded";
    const date = new Date(value);
    if (Number.isNaN(date.getTime())) return String(value);
    return date.toLocaleString([], {
      month: "short",
      day: "numeric",
      hour: "2-digit",
      minute: "2-digit",
    });
  }

  function providerLabel(provider) {
    if (provider === "strava") return "Strava";
    if (provider === "coros") return "COROS";
    return String(provider || "Provider").replace(/(^|[_-])(\w)/g, (_, prefix, letter) => `${prefix}${letter.toUpperCase()}`);
  }

  function statusLabel(upload) {
    if (upload.status === "uploaded") return "Uploaded";
    if (upload.status === "failed") return "Failed";
    if (upload.status === "pending" && Number(upload.attempts) > 0) return "Retrying";
    return "Pending";
  }

  function rideStatus(ride) {
    const list = ride.uploads || [];
    if (list.some((upload) => upload.status === "failed")) {
      return { label: "Needs attention", className: "failed" };
    }
    if (list.length > 0 && list.every((upload) => upload.status === "uploaded")) {
      return { label: "Uploaded", className: "uploaded" };
    }
    if (list.some((upload) => upload.status === "pending")) {
      return { label: "In progress", className: "pending" };
    }
    return { label: "Queued", className: "pending" };
  }

  async function api(path, options = {}) {
    const headers = new Headers(options.headers || {});
    if (state.token) headers.set("X-Kycycle-Token", state.token);
    let response;
    try {
      response = await fetch(path, { ...options, headers });
    } catch {
      const error = new Error("Relay is not reachable.");
      error.network = true;
      throw error;
    }
    const text = await response.text();
    let body = null;
    if (text) {
      try {
        body = JSON.parse(text);
      } catch {
        body = text;
      }
    }
    if (!response.ok) {
      const error = new Error((body && body.message) || `Request failed (${response.status})`);
      error.status = response.status;
      error.code = body && body.error;
      throw error;
    }
    return body;
  }

  function setConnection(label, stateName) {
    const element = $("#connection");
    element.dataset.state = stateName;
    $("#connection-label").textContent = label;
  }

  function showToast(message, tone = "info") {
    const region = $("#toast-region");
    const toast = document.createElement("div");
    toast.className = `toast${tone === "error" ? " is-error" : tone === "success" ? " is-success" : ""}`;
    toast.textContent = message;
    region.appendChild(toast);
    setTimeout(() => toast.remove(), 5000);
  }

  function setFeedback(message, tone = "") {
    uploads.feedback.textContent = message || "";
    uploads.feedback.className = `feedback${tone ? ` is-${tone}` : ""}`;
  }

  function renderMode() {
    const status = state.status || {};
    let mode = "Upload relay";
    if (status.upload_mode === "mock") {
      mode = "Mock uploaders";
    } else if (status.provider_modes) {
      const parts = Object.entries(status.provider_modes).map(([provider, providerMode]) => (
        providerMode === "strava" ? "Strava live" : `${providerLabel(provider)} mock`
      ));
      mode = parts.join(" · ");
    }
    $("#mode-badge").textContent = mode;
  }

  function renderStrava() {
    const button = $("#strava-button");
    if (!button) return;
    const configured = !!(state.status && state.status.strava_oauth_configured);
    button.hidden = !configured;
    if (!configured) return;
    const connected = !!(state.status && state.status.strava_connected);
    button.textContent = connected ? "Reconnect Strava" : "Connect Strava";
    button.title = connected
      ? `Connected Strava athlete ${state.status.strava_athlete_id || "unknown"}`
      : "Connect a Strava account to the relay";
  }

  function renderSummary() {
    const container = $("#summary");
    if (!state.status) {
      container.innerHTML = "";
      return;
    }
    const counts = state.status.uploads || {};
    container.innerHTML = [
      ["Rides", state.status.rides ?? 0, ""],
      ["Uploaded", counts.uploaded ?? 0, "is-success"],
      ["Waiting", counts.pending ?? 0, "is-warning"],
      ["Failed", counts.failed ?? 0, counts.failed ? "is-danger" : ""],
    ].map(([label, value, className]) => `
      <span class="summary-item ${className}">
        <strong>${escapeHtml(value)}</strong>${escapeHtml(label)}
      </span>
    `).join("");
  }

  function renderAuth() {
    $("#auth-banner").hidden = !state.authNeeded;
  }

  function rideMatchesFilter(ride, filter) {
    if (filter === "all") return true;
    const list = ride.uploads || [];
    if (filter === "uploaded") return list.length > 0 && list.every((upload) => upload.status === "uploaded");
    if (filter === "pending") return list.some((upload) => upload.status === "pending");
    if (filter === "failed") return list.some((upload) => upload.status === "failed");
    return true;
  }

  function renderFilters() {
    $$(".filter").forEach((button) => {
      const active = button.dataset.filter === state.filter;
      button.classList.toggle("is-active", active);
      button.setAttribute("aria-pressed", String(active));
    });
  }

  function statusPill(upload) {
    return `
      <span class="status-pill is-${escapeHtml(upload.status)}">
        <span class="dot" aria-hidden="true"></span>
        ${escapeHtml(providerLabel(upload.provider))} · ${escapeHtml(statusLabel(upload))}
      </span>
    `;
  }

  function renderRides() {
    const container = $("#rides-container");
    const subtitle = $("#rides-subtitle");
    const filtered = state.rides.filter((ride) => rideMatchesFilter(ride, state.filter));
    const total = state.rides.length;
    const filterText = {
      all: total ? "All rides" : "No rides yet",
      pending: "Uploads in progress",
      uploaded: "Completed uploads",
      failed: "Uploads needing attention",
    }[state.filter] || "All rides";
    subtitle.textContent = total ? `${filterText} · ${filtered.length} of ${total}` : "No rides have been ingested yet.";

    if (state.loading && total === 0) {
      container.innerHTML = `
        <div class="loading-state" role="status" aria-label="Loading rides">
          <span class="skeleton skeleton-wide"></span>
          <span class="skeleton"></span>
          <span class="skeleton skeleton-short"></span>
        </div>
      `;
      return;
    }

    if (total === 0) {
      container.innerHTML = `
        <div class="empty-state">
          <h3>No rides yet</h3>
          <p>Upload a FIT or TCX export to start the provider queue.</p>
          <button class="button button-primary" type="button" data-action="choose-files">Choose files</button>
        </div>
      `;
      return;
    }

    if (filtered.length === 0) {
      container.innerHTML = `
        <div class="empty-state">
          <h3>Nothing in this view</h3>
          <p>There are no rides matching this filter right now.</p>
          <button class="button button-secondary" type="button" data-action="clear-filter">Show all rides</button>
        </div>
      `;
      return;
    }

    const rows = filtered.map((ride) => {
      const selected = ride.id === state.selectedId;
      return `
        <tr class="ride-row${selected ? " is-selected" : ""}">
          <td>
            <div class="ride-main">
              <button class="link-button" type="button" data-action="select-ride" data-id="${ride.id}">
                ${escapeHtml(ride.filename)}
              </button>
              <span class="ride-meta">#${escapeHtml(ride.id)} · ${escapeHtml(String(ride.format).toUpperCase())} · ${escapeHtml(formatBytes(ride.size))}</span>
            </div>
          </td>
          <td>
            <div class="provider-pills">
              ${(ride.uploads || []).map(statusPill).join("")}
            </div>
          </td>
          <td><span class="received">${escapeHtml(formatDate(ride.received_at))}</span></td>
          <td>
            <button class="icon-button" type="button" data-action="select-ride" data-id="${ride.id}" aria-label="Inspect ${escapeHtml(ride.filename)}">
              <svg viewBox="0 0 20 20" aria-hidden="true"><path d="m7.5 5 5 5-5 5"/></svg>
            </button>
          </td>
        </tr>
      `;
    }).join("");

    container.innerHTML = `
      <table class="rides-table">
        <thead>
          <tr>
            <th scope="col">Ride</th>
            <th scope="col">Providers</th>
            <th scope="col">Received</th>
            <th scope="col"><span class="sr-only">Inspect</span></th>
          </tr>
        </thead>
        <tbody>${rows}</tbody>
      </table>
    `;
  }

  function providerCard(ride, upload) {
    const label = statusLabel(upload);
    const attempts = Number(upload.attempts) || 0;
    const maxAttempts = Number(upload.max_attempts) || 1;
    const details = [];
    details.push(`<p>${attempts} of ${maxAttempts} attempts</p>`);
    if (upload.remote_id) details.push(`<p>Remote ID: <span class="mono">${escapeHtml(upload.remote_id)}</span></p>`);
    if (upload.status === "pending" && attempts > 0) details.push("<p>Waiting for the next retry.</p>");
    if (upload.last_error) details.push(`<p class="provider-error">${escapeHtml(upload.last_error)}</p>`);
    const retry = upload.status !== "uploaded" ? `
      <button class="button button-secondary" type="button" data-action="retry-provider" data-id="${ride.id}" data-provider="${escapeHtml(upload.provider)}">
        Retry ${escapeHtml(providerLabel(upload.provider))}
      </button>
    ` : "";
    return `
      <div class="provider-card">
        <div class="provider-card-head">
          <h4>${escapeHtml(providerLabel(upload.provider))}</h4>
          <span class="status-pill is-${escapeHtml(upload.status)}">
            <span class="dot" aria-hidden="true"></span>${escapeHtml(label)}
          </span>
        </div>
        ${details.join("")}
        ${retry}
      </div>
    `;
  }

  function renderDetail() {
    const container = $("#detail");
    const ride = state.rides.find((item) => item.id === state.selectedId);
    if (!ride) {
      container.innerHTML = `
        <div class="empty-detail">
          <span class="empty-icon" aria-hidden="true">
            <svg viewBox="0 0 24 24"><path d="M5 4h14v16H5zM8 8h8M8 12h5M8 16h7"/></svg>
          </span>
          <h2 id="detail-title">Inspect a ride</h2>
          <p>Select a ride from the queue to see its provider states, metadata, and retry options.</p>
        </div>
      `;
      return;
    }
    const status = rideStatus(ride);
    const retryAll = (ride.uploads || []).some((upload) => upload.status !== "uploaded");
    container.innerHTML = `
      <div class="detail-heading">
        <div>
          <h2 id="detail-title">${escapeHtml(ride.filename)}</h2>
          <span class="detail-id">Ride #${escapeHtml(ride.id)} · ${escapeHtml(ride.external_id)}</span>
        </div>
        <span class="status-pill is-${status.className}">
          <span class="dot" aria-hidden="true"></span>${escapeHtml(status.label)}
        </span>
      </div>
      <section class="detail-section">
        <h3>File</h3>
        <dl class="meta-grid">
          <div><dt>Format</dt><dd>${escapeHtml(String(ride.format).toUpperCase())}</dd></div>
          <div><dt>Size</dt><dd>${escapeHtml(formatBytes(ride.size))}</dd></div>
          <div><dt>Received</dt><dd>${escapeHtml(formatDate(ride.received_at))}</dd></div>
          <div><dt>Source</dt><dd>${escapeHtml(ride.source)}</dd></div>
          <div class="wide"><dt>SHA-256</dt><dd class="mono">${escapeHtml(ride.sha256)}</dd></div>
        </dl>
      </section>
      <section class="detail-section">
        <h3>Providers</h3>
        <div class="provider-list">
          ${(ride.uploads || []).map((upload) => providerCard(ride, upload)).join("")}
        </div>
        ${retryAll ? `
          <div class="detail-actions">
            <button class="button button-secondary" type="button" data-action="retry-ride" data-id="${ride.id}">
              Retry pending uploads
            </button>
          </div>
        ` : ""}
      </section>
      <details class="raw-record">
        <summary>Raw record</summary>
        <pre>${escapeHtml(JSON.stringify(ride, null, 2))}</pre>
      </details>
    `;
  }

  function fileKey(file) {
    return `${file.name}:${file.size}:${file.lastModified}`;
  }

  function renderSelectedFiles() {
    const files = state.selectedFiles;
    const count = files.length;
    uploads.count.textContent = count === 0 ? "No files selected" : `${count} ${count === 1 ? "file" : "files"} selected`;
    uploads.selected.hidden = count === 0;
    uploads.uploadButton.disabled = count === 0 || state.uploadBusy;
    uploads.clearButton.disabled = count === 0 || state.uploadBusy;
    uploads.uploadButton.textContent = state.uploadBusy ? "Uploading..." : "Upload files";
    if (count === 0) {
      uploads.selected.innerHTML = "";
      return;
    }
    uploads.selected.innerHTML = files.map((file, index) => `
      <div class="selected-file">
        <span class="selected-file-info">
          <span class="selected-file-name">${escapeHtml(file.name)}</span>
          <span class="selected-file-meta">${escapeHtml(formatBytes(file.size))}</span>
        </span>
        <button class="file-remove" type="button" data-action="remove-file" data-index="${index}" aria-label="Remove ${escapeHtml(file.name)}">Remove</button>
      </div>
    `).join("");
  }

  function addFiles(fileList) {
    const incoming = Array.from(fileList || []);
    if (incoming.length === 0) return;
    const existing = new Set(state.selectedFiles.map(fileKey));
    let rejected = 0;
    for (const file of incoming) {
      const extension = (file.name.split(".").pop() || "").toLowerCase();
      if (!file.name || !["fit", "tcx"].includes(extension)) {
        rejected += 1;
        continue;
      }
      if (!existing.has(fileKey(file))) {
        existing.add(fileKey(file));
        state.selectedFiles.push(file);
      }
    }
    if (rejected > 0) {
      setFeedback("Only .fit and .tcx files can be uploaded.", "error");
    } else {
      setFeedback("");
    }
    renderSelectedFiles();
  }

  async function uploadSelected() {
    if (state.uploadBusy || state.selectedFiles.length === 0) return;
    const files = [...state.selectedFiles];
    state.uploadBusy = true;
    renderSelectedFiles();
    setFeedback("Uploading...");
    const failed = new Set();
    let uploaded = 0;
    let duplicates = 0;
    let lastRideId = null;
    for (const file of files) {
      try {
        const result = await api(`/v1/rides?filename=${encodeURIComponent(file.name)}`, {
          method: "POST",
          headers: { "Content-Type": "application/octet-stream" },
          body: file,
        });
        if (result.duplicate) duplicates += 1;
        else uploaded += 1;
        if (result.ride && result.ride.id) lastRideId = result.ride.id;
      } catch (error) {
        failed.add(fileKey(file));
      }
    }
    state.uploadBusy = false;
    state.selectedFiles = files.filter((file) => failed.has(fileKey(file)));
    if (failed.size === 0) setFeedback("");
    else setFeedback(`${failed.size} ${failed.size === 1 ? "file" : "files"} could not be uploaded. Check the file and try again.`, "error");
    if (lastRideId !== null) state.selectedId = lastRideId;
    const parts = [];
    if (uploaded) parts.push(`Uploaded ${uploaded}`);
    if (duplicates) parts.push(`skipped ${duplicates} duplicate${duplicates === 1 ? "" : "s"}`);
    if (failed.size) parts.push(`${failed.size} failed`);
    const message = parts.length ? `${parts.join(", ")}.` : "No files changed.";
    if (failed.size) showToast(message, "error");
    else showToast(message, "success");
    renderSelectedFiles();
    await refresh({ silent: true });
  }

  async function syncNow() {
    if (state.syncBusy) return;
    state.syncBusy = true;
    const button = $("#sync-button");
    button.disabled = true;
    try {
      const result = await api("/v1/sync?force=1", { method: "POST" });
      const parts = [];
      if (result.uploaded) parts.push(`${result.uploaded} uploaded`);
      if (result.retrying) parts.push(`${result.retrying} retrying`);
      if (result.failed) parts.push(`${result.failed} failed`);
      showToast(parts.length ? `Queue processed: ${parts.join(", ")}.` : "Queue checked. Nothing was due.", result.failed ? "error" : "success");
      await refresh({ silent: true });
    } catch (error) {
      showToast(error.message, "error");
    } finally {
      state.syncBusy = false;
      button.disabled = false;
    }
  }

  async function retryUpload(rideId, provider = null) {
    const label = provider ? providerLabel(provider) : "pending uploads";
    try {
      const path = provider
        ? `/v1/rides/${rideId}/retry?provider=${encodeURIComponent(provider)}`
        : `/v1/rides/${rideId}/retry`;
      const retried = await api(path, { method: "POST" });
      const sync = await api("/v1/sync?force=1", { method: "POST" });
      const summary = sync.uploaded ? `${sync.uploaded} uploaded` : sync.retrying ? `${sync.retrying} retrying` : "nothing was due";
      showToast(`Retry ${label}: ${summary}.`, sync.failed ? "error" : "success");
      await refresh({ silent: true });
    } catch (error) {
      showToast(error.message, "error");
    }
  }

  function saveToken(token) {
    const cleaned = token.trim();
    storeToken(cleaned);
    const input = $("#token-input");
    if (input) input.value = "";
    input.placeholder = cleaned ? "Token saved" : "Paste token";
    const bannerInput = $("#banner-token-input");
    if (bannerInput) bannerInput.value = "";
    refresh();
  }

  async function refresh({ silent = false } = {}) {
    try {
      const [status, ridesResponse] = await Promise.all([api("/v1/status"), api("/v1/rides")]);
      state.status = status;
      state.rides = Array.isArray(ridesResponse.rides) ? ridesResponse.rides : [];
      state.authNeeded = false;
      state.loading = false;
      setConnection("Live", "online");
      if (state.selectedId !== null && !state.rides.some((ride) => ride.id === state.selectedId)) {
        state.selectedId = null;
      }
    } catch (error) {
      if (error.status === 401) {
        state.authNeeded = true;
        state.loading = false;
        setConnection("Auth required", "error");
      } else {
        setConnection(error.network ? "Offline" : "Error", "error");
        if (!silent) showToast(error.message, "error");
      }
    }
    render();
  }

  function render() {
    renderMode();
    renderStrava();
    renderSummary();
    renderAuth();
    renderFilters();
    renderRides();
    renderDetail();
    renderSelectedFiles();
  }

  function openFilePicker() {
    uploads.fileInput.click();
  }

  uploads.dropzone.addEventListener("click", (event) => {
    if (event.target !== uploads.fileInput) openFilePicker();
  });
  uploads.dropzone.addEventListener("keydown", (event) => {
    if (event.key === "Enter" || event.key === " ") {
      event.preventDefault();
      openFilePicker();
    }
  });
  uploads.fileInput.addEventListener("change", () => {
    addFiles(uploads.fileInput.files);
    uploads.fileInput.value = "";
  });
  ["dragenter", "dragover"].forEach((eventName) => {
    uploads.dropzone.addEventListener(eventName, (event) => {
      event.preventDefault();
      uploads.dropzone.classList.add("is-dragging");
    });
  });
  ["dragleave", "drop"].forEach((eventName) => {
    uploads.dropzone.addEventListener(eventName, (event) => {
      event.preventDefault();
      uploads.dropzone.classList.remove("is-dragging");
    });
  });
  uploads.dropzone.addEventListener("drop", (event) => {
    addFiles(event.dataTransfer && event.dataTransfer.files);
  });
  uploads.uploadButton.addEventListener("click", uploadSelected);
  uploads.clearButton.addEventListener("click", () => {
    if (state.uploadBusy) return;
    state.selectedFiles = [];
    setFeedback("");
    renderSelectedFiles();
  });
  uploads.selected.addEventListener("click", (event) => {
    const button = event.target.closest("[data-action='remove-file']");
    if (!button || state.uploadBusy) return;
    const index = Number(button.dataset.index);
    if (Number.isInteger(index) && index >= 0) {
      state.selectedFiles.splice(index, 1);
      renderSelectedFiles();
    }
  });

  $("#sync-button").addEventListener("click", syncNow);
  const stravaButton = $("#strava-button");
  if (stravaButton) {
    stravaButton.addEventListener("click", async () => {
      try {
        const result = await api("/v1/strava/authorize");
        if (result && result.url) window.location.assign(result.url);
      } catch (error) {
        showToast(error.message, "error");
      }
    });
  }
  $$(".filter").forEach((button) => {
    button.addEventListener("click", () => {
      state.filter = button.dataset.filter || "all";
      renderFilters();
      renderRides();
    });
  });

  document.addEventListener("click", (event) => {
    const conflictTarget = event.target.closest("[data-action]");
    if (conflictTarget) {
      const action = conflictTarget.dataset.action;
      if (action === "choose-files") {
        openFilePicker();
        return;
      }
      if (action === "clear-filter") {
        state.filter = "all";
        renderFilters();
        renderRides();
        return;
      }
      if (action === "select-ride") {
        const id = Number(conflictTarget.dataset.id);
        if (Number.isInteger(id)) {
          state.selectedId = id;
          renderRides();
          renderDetail();
        }
        return;
      }
      if (action === "retry-provider") {
        const id = Number(conflictTarget.dataset.id);
        if (Number.isInteger(id)) retryUpload(id, conflictTarget.dataset.provider || null);
        return;
      }
      if (action === "retry-ride") {
        const id = Number(conflictTarget.dataset.id);
        if (Number.isInteger(id)) retryUpload(id);
        return;
      }
    }
    const row = event.target.closest(".ride-row");
    if (row && !event.target.closest("button, a")) {
      const id = Number(row.querySelector("[data-action='select-ride']")?.dataset.id);
      if (Number.isInteger(id)) {
        state.selectedId = id;
        renderRides();
        renderDetail();
      }
    }
  });

  $("#token-form").addEventListener("submit", (event) => {
    event.preventDefault();
    const input = $("#token-input");
    if (input.value.trim()) {
      saveToken(input.value);
      const menu = $(".token-menu");
      if (menu) menu.removeAttribute("open");
    }
  });
  $("#token-clear").addEventListener("click", () => {
    saveToken("");
  });
  $("#banner-token-form").addEventListener("submit", (event) => {
    event.preventDefault();
    const input = $("#banner-token-input");
    if (input.value.trim()) saveToken(input.value);
  });

  const tokenInput = $("#token-input");
  if (state.token) tokenInput.placeholder = "Token saved";

  const query = new URLSearchParams(window.location.search);
  if (query.get("strava") === "connected") {
    showToast("Strava connected.", "success");
  } else if (query.get("strava") === "error") {
    showToast(`Strava connection failed (${query.get("reason") || "error"}).`, "error");
  }
  if (query.has("strava") && window.history && window.history.replaceState) {
    window.history.replaceState({}, document.title, window.location.pathname);
  }

  render();
  refresh();
  setInterval(() => {
    if (!document.hidden && !state.authNeeded) refresh({ silent: true });
  }, 4000);
})();

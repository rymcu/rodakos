// Run with playwright-cli run-code --filename after opening the local Studio.
async page => {
  const check = (condition, message) => {
    if (!condition) throw new Error(message);
  };
  const ui = selector => page.locator(selector);
  const step = n => ui('.wiz-step[data-step="' + n + '"]').click();
  const requests = [];
  let mockImage = false;
  let mockBuildSaved = false;
  let mockRunningBuild = false;
  let mockNewProduct = null;
  let mockUpdatedDeviceName = null;
  let failNextBootstrap = false;
  let finishRunningStream = null;
  let releaseOld;
  const delayed = new Promise(resolve => { releaseOld = resolve; });
  const intercept = async route => {
    const request = route.request();
    const path = new URL(request.url()).pathname;
    if (request.method() === "GET" && path === "/api/bootstrap") {
      if (failNextBootstrap) {
        failNextBootstrap = false;
        return route.fulfill({ status: 500, json: { error: "Bootstrap transient failure" } });
      }
      if (mockNewProduct || mockUpdatedDeviceName) {
        const response = await route.fetch();
        const json = await response.json();
        if (mockUpdatedDeviceName) {
          const existing = json.products.find(p => p.product === "env_display_node");
          if (existing) existing.device_name = mockUpdatedDeviceName;
        }
        if (mockNewProduct) {
          json.products.push({ ...json.products[0], product: mockNewProduct });
        }
        return route.fulfill({ response, json });
      }
    }
    if (request.method() === "GET" && path === "/api/build/stream" && finishRunningStream) {
      const snap = await finishRunningStream;
      return route.fulfill({
        status: 200,
        contentType: "text/event-stream; charset=utf-8",
        body: "event: status\ndata: " + JSON.stringify(snap) + "\n\n",
      });
    }
    if (request.method() !== "POST") return route.continue();
    if (path === "/api/products/preview") return route.continue();
    if (path === "/api/evaluate") {
      const response = await route.fetch();
      if (request.postDataJSON().product === "BADID") await delayed;
      const json = await response.json();
      if (mockImage) {
        json.existing_artifact = {
          bin_exists: true, recipe_matches: false, sha256: "test", image_size_bytes: 1234,
          build_dir: json.preview.build_dir, image_modified: 1700000000,
          bin_path: json.preview.build_dir + "/rodakos.bin",
        };
      }
      return route.fulfill({ response, json });
    }
    requests.push(request.postDataJSON());
    if (path === "/api/build/start" && mockBuildSaved) {
      const { action, draft } = request.postDataJSON();
      return route.fulfill({ json: {
        job_id: 99, state: mockRunningBuild ? "running" : "succeeded", action, target: draft.product,
        elapsed_seconds: 1, return_code: mockRunningBuild ? null : 0,
        progress: { current: 0, total: 0, stage: "" }, log_count: 1, artifact: null,
        logs: [{ seq: 1, stream: "system", line: "Saved declarative product '" + draft.product + "' -> a & b" }],
      } });
    }
    return route.fulfill({ status: 409, json: { error: "Test intercepted request" } });
  };
  const ready = () => page.waitForFunction(() => {
    const status = document.querySelector("#wizValidDot")?.textContent;
    return status && /配置就绪|冲突|项提示|容量超限/.test(status) && document.querySelector(".scenario-card");
  });
  const edit = async (selector, value) => {
    await ui(selector).fill(value);
    await ready();
  };
  const preset = async key => {
    await ui("#presetSelect").focus();
    await ui("#presetSelect").selectOption(key);
    await ready();
  };
  await page.route("**/api/**", intercept);
  try {
    await page.setViewportSize({ width: 1366, height: 768 });
    await page.evaluate(() => localStorage.clear());
    await page.reload();
    await ui(".scenario-card").first().waitFor();
    check(await ui("#draftRestore").isHidden(), "Restore prompt without a stored draft");
    check(Boolean(await ui("#presetSelect").getAttribute("aria-label")), "Preset select has no accessible name");
    const cancelShown = await ui("#btnCancelBuild").evaluate(el => {
      el.classList.remove("hidden");
      const shown = getComputedStyle(el).display !== "none";
      el.classList.add("hidden");
      return shown;
    });
    check(cancelShown, "Guided mode hides the stop button");
    await ui("#btnBuildMenu").focus();
    await page.keyboard.press("ArrowDown");
    for (let i = 0; i < 3; i++) await page.keyboard.press("ArrowDown");
    check(await ui("#buildMenu .menu-item:focus").count(), "Build menu focus lost on a hidden item");
    await page.keyboard.press("Escape");
    await step(5);
    const key = await ui("#inputProductKey").inputValue();
    await edit("#wizInputDeviceName", "Studio Lab");
    check(await ui("#inputProductKey").inputValue() === key, "Device name changed the product key");
    await ui("#btnWizCompile").click();
    await ui("#confirmChanges summary").first().waitFor();
    check((await ui("#confirmChanges").innerText()).includes("Studio Lab"), "Missing product diff");
    await page.keyboard.press("Escape");
    check(!requests.length, "Cancel submitted a write");

    await edit("#wizInputProductId", "");
    check(await ui("#btnWizCompile").isDisabled(), "Blank product ID accepted");
    await edit("#wizInputProductId", "my_test_product");
    await preset("product:esp32_oled_button_node");
    await preset("__custom__");
    check(await ui("#wizInputProductId").inputValue() === "my_test_product", "Lost custom ID");
    check(await ui("#wizInputDeviceName").inputValue() === "Studio Lab", "Lost name");

    await ui("#wizInputProductId").fill("BADID");
    check(await ui("#btnWizCompile").isDisabled(), "Actions enabled while evaluating");
    await edit("#wizInputProductId", "good_id");
    const old = page.waitForResponse(r => r.url().endsWith("/api/evaluate") && r.request().postDataJSON().product === "BADID");
    releaseOld();
    await (await old).finished();
    await page.evaluate(() => new Promise(resolve => requestAnimationFrame(() => resolve())));
    check((await ui("#wizReviewSummary").innerText()).includes("build/good_id/"), "Old response overwrote preview");

    await preset("product:env_display_node");
    await step(1);
    await ui('.wiz-step[data-step="5"]').focus();
    await page.keyboard.press("Tab");
    check(await ui('input[name=scenario]:focus').count(), "Scenario skipped by Tab");
    await step(3);
    check(await ui(".amend-file-tag:visible").count() === 0, "Guided wiring shows amend file names");
    const cs = ui("#wizPeriphMount [data-lcd-field=cs]");
    await cs.fill("11");
    await cs.press("Tab");
    await ready();
    check(await ui("#wizPeriphMount [data-lcd-field=dc]:focus").count(), "Lost focus after Tab");
    check(await ui("#wizPeriphMount [aria-invalid=true]").count() === 2, "Missing conflict indicators");
    check(await ui("#btnQuickFlash").isDisabled(), "Invalid draft allows quick flash");
    await step(5);
    check(await ui("#wizFlashModes .flash-mode-card").count() === 4, "Wizard flash cards missing");
    await ui("#wizFlashModes [data-fmode=VerifyOnly]").click();
    await ready();
    check(await ui("#artifactFlashStudioMount .flash-mode-card.active").getAttribute("data-fmode") === "VerifyOnly", "Wizard flash mode not shared with flash panel");
    await ui("#wizValidDot").click();
    check(await ui("#wizPeriphMount [aria-invalid=true]:focus").count(), "No jump to conflict");
    check(await ui('.wiz-step[data-step="3"].has-error').count(), "Conflict step not flagged");
    await ui("#wizPeriphMount [data-lcd-field=dc]").focus();
    await ui("#wizWiringErrors .issue-link").first().click();
    check(await ui("#wizPeriphMount [aria-invalid=true]:focus").count(), "Issue link did not focus the field");
    await page.reload();
    await ui("#btnRestoreDraft").click();
    await ready();
    check(await page.evaluate(() => document.body.dataset.step) === "3", "Draft step not restored");
    check(await cs.inputValue() === "11", "Draft wiring not restored");
    await cs.fill("10");
    await cs.press("Tab");
    await ready();
    await step(4);
    for (const box of (await ui("#wizProvisionToggles input").all()).slice(0, 2)) {
      await box.uncheck();
      await ready();
    }
    check((await ui("#wizWarnings").innerText()).includes("配网"), "Missing onboarding warning");
    check(!(await ui("#wizProvisionToggles input[data-key=CONFIG_SPIRAM]").count()), "Duplicate PSRAM toggle");
    check((await ui("#wizProvisionToggles .wiz-derived-row").innerText()).includes("模组规格"), "PSRAM source not shown");

    await preset("product:env_display_node");
    await ui("#btnModeExpert").click();
    const psramRows = await page.evaluate(() => [...document.querySelectorAll(".sb-row")]
      .filter(row => row.querySelector(".sb-key")?.textContent.startsWith("CONFIG_SPIRAM"))
      .map(row => row.querySelector("input").disabled));
    check(psramRows.length === 2 && psramRows.every(Boolean), "Expert PSRAM switches are editable");
    check(await ui(".topbar").evaluate(el => el.getBoundingClientRect().height) < 70, "Expert top bar wraps at 1366 px");
    await page.setViewportSize({ width: 1024, height: 768 });
    check(await ui(".topbar").evaluate(el => el.getBoundingClientRect().height) < 70, "Expert top bar wraps at 1024 px");
    check(await ui("#btnToggleConsole").evaluate(el => el.textContent.includes("终端")), "Icon-only layout button lost its name");
    await page.setViewportSize({ width: 1366, height: 768 });
    await ui("#btnBuildMenu").focus();
    await page.keyboard.press("ArrowDown");
    check(await ui("#btnValidate:focus").count(), "Build menu does not focus its first item");
    await page.keyboard.press("Escape");
    check(await ui("#buildMenu").isHidden() && await ui("#btnBuildMenu:focus").count(), "Escape does not close the build menu");
    await ui("[data-view=artifact]").click();
    await ui("#artifactFlashStudioMount [data-fmode=VerifyOnly]").click();
    await ui("#studioPortCustomInput").fill("COM99");
    check(await ui("[data-port]").evaluateAll(es => es.every(e => e.value === "COM99")), "Port mismatch");
    const submit = async () => {
      await ui("#btnQuickFlash").click();
      const reply = page.waitForResponse("**/api/build/start");
      await ui("#confirmAccept").click();
      await reply;
      await ui("#btnHideConsoleInline").click();
      return requests.at(-1);
    };
    const read = (await submit()).flash_options;
    check(read.port === "COM99" && read.flash_mode === "VerifyOnly" && !read.verify_boot, "Unsafe override");
    mockImage = true;
    await ui("#artifactFlashStudioMount [data-fmode=PreserveNvs]").click();
    await edit("#inputDeviceName", "New draft");
    check((await submit()).action === "build_and_flash", "Old image reused");
    mockImage = false;
    await preset("board:rymcu_bigsmart");
    check(!(await ui(".scenario-card.selected").count()), "Stale scenario");
    await ui("[data-view=dag]").click();
    const size = await ui(".dag-node text").first().evaluate(el => parseFloat(getComputedStyle(el).fontSize) * el.getScreenCTM().a);
    check(size >= 12, "Unreadable graph");
    await page.setViewportSize({ width: 1280, height: 768 });
    await page.waitForTimeout(250);
    check(await page.evaluate(() => document.querySelector("#dagSvg").getBoundingClientRect().width <= document.querySelector("#dagCanvasWrap").clientWidth), "Dependency graph clipped at 1280 px");
    await page.setViewportSize({ width: 1366, height: 768 });

    // Multi-draft restore/discard isolation and storage write-failure recovery.
    await ui("#btnModeGuided").click();
    await preset("product:env_display_node");
    await step(5);
    await edit("#wizInputProductId", "seed_draft_base");
    const baseDraft = await page.evaluate(() => {
      const key = Object.keys(localStorage).find(k => k.startsWith("rodakos.studio.draft.v2:"));
      return key ? JSON.parse(localStorage.getItem(key)).draft : null;
    });
    check(Boolean(baseDraft), "Seed draft not written to localStorage");
    const seedTwoDrafts = async () => {
      await page.evaluate(draft => {
        localStorage.clear();
        const now = Date.now();
        localStorage.setItem("rodakos.studio.draft.v2:tab_older", JSON.stringify({
          version: 2,
          savedAt: now - 60000,
          wizStep: 5,
          experience: "guided",
          draft: { ...draft, product: "tab_older_node", device_name: "Older Tab" },
          selectedScenario: null,
        }));
        localStorage.setItem("rodakos.studio.draft.v2:tab_newer", JSON.stringify({
          version: 2,
          savedAt: now - 10000,
          wizStep: 5,
          experience: "expert",
          draft: { ...draft, product: "tab_newer_node", device_name: "Newer Tab" },
          selectedScenario: null,
        }));
      }, baseDraft);
      await page.reload();
      await ui("#draftRestore").waitFor({ state: "visible" });
    };

    await seedTwoDrafts();
    check(await ui("#draftRestoreSelect").isVisible(), "Draft selector hidden with multiple drafts");
    check(await ui("#draftRestoreSelect option").count() === 2, "Expected two stored draft options");
    check(await ui("#draftRestoreSelect").inputValue() === "rodakos.studio.draft.v2:tab_newer", "Newest draft not selected by default");
    await ui("#btnRestoreDraft").click();
    await ready();
    check(await ui("#inputProductId").inputValue() === "tab_newer_node", "Newer draft not restored");
    check(await page.evaluate(() => !document.body.classList.contains("guided")), "Expert workspace not restored");
    const afterRestoreKeys = await page.evaluate(() => ({
      older: localStorage.getItem("rodakos.studio.draft.v2:tab_older"),
      newer: localStorage.getItem("rodakos.studio.draft.v2:tab_newer"),
    }));
    check(Boolean(afterRestoreKeys.older), "Restoring one draft deleted the other closed tab's draft");
    check(afterRestoreKeys.newer === null, "Restored source draft key was not cleaned up");
    await ui("#btnModeGuided").click();
    const persistedExp = await page.evaluate(() => {
      const key = Object.keys(localStorage).find(k => k.startsWith("rodakos.studio.draft.v2:") && k !== "rodakos.studio.draft.v2:tab_older");
      return key ? JSON.parse(localStorage.getItem(key)).experience : null;
    });
    check(persistedExp === "guided", "Switching experience mode did not persist workspace");

    await seedTwoDrafts();
    await ui("#draftRestoreSelect").selectOption("rodakos.studio.draft.v2:tab_older");
    await ui("#btnDiscardDraft").click();
    const afterSelectDiscard = await page.evaluate(() => ({
      older: localStorage.getItem("rodakos.studio.draft.v2:tab_older"),
      newer: localStorage.getItem("rodakos.studio.draft.v2:tab_newer"),
    }));
    check(afterSelectDiscard.older === null && Boolean(afterSelectDiscard.newer), "Discarding selected older draft affected the newer draft");
    check(await ui("#draftRestore").isVisible() && (await ui("#draftRestore").innerText()).includes("tab_newer_node"), "Newer draft not surfaced after discarding older draft");

    await seedTwoDrafts();
    await ui("#btnDiscardDraft").click();
    const afterDiscardKeys = await page.evaluate(() => ({
      older: localStorage.getItem("rodakos.studio.draft.v2:tab_older"),
      newer: localStorage.getItem("rodakos.studio.draft.v2:tab_newer"),
    }));
    check(afterDiscardKeys.newer === null, "Discarded draft key was not deleted");
    check(Boolean(afterDiscardKeys.older), "Discarding one draft deleted the other closed tab's draft");
    check(await ui("#draftRestore").isVisible() && await ui("#draftRestoreSelect").isHidden(), "Remaining draft not surfaced after discard");
    await ui("#btnRestoreDraft").click();
    await ready();
    check(await ui("#wizInputProductId").inputValue() === "tab_older_node", "Remaining older draft could not be restored");

    await page.evaluate(draft => {
      localStorage.clear();
      localStorage.setItem("rodakos.studio.draft.v2:quota_case", JSON.stringify({
        version: 2,
        savedAt: Date.now() - 5000,
        wizStep: 5,
        experience: "guided",
        draft: { ...draft, product: "quota_safe_node", device_name: "Quota Safe" },
        selectedScenario: null,
      }));
    }, baseDraft);
    await page.reload();
    await ui("#draftRestore").waitFor({ state: "visible" });
    await page.evaluate(() => {
      Storage.prototype.setItem = () => {
        throw new DOMException("Quota exceeded", "QuotaExceededError");
      };
    });
    await ui("#btnRestoreDraft").click();
    await ready();
    check(await ui("#wizInputProductId").inputValue() === "quota_safe_node", "Draft did not load into UI when storage failed");
    check(await page.evaluate(() => localStorage.getItem("rodakos.studio.draft.v2:quota_case") !== null), "Original backup deleted after storage write failure");
    const acceptBeforeUnload = dialog => dialog.accept();
    page.on("dialog", acceptBeforeUnload);
    try {
      await page.reload();
    } finally {
      page.off("dialog", acceptBeforeUnload);
    }
    await ui("#draftRestore").waitFor({ state: "visible" });
    check((await ui("#draftRestore").innerText()).includes("quota_safe_node"), "Backup lost after reload following write failure");
    await ui("#btnRestoreDraft").click();
    await ready();
    check(await ui("#wizInputProductId").inputValue() === "quota_safe_node", "Backup could not be restored after reload");
    check(await page.evaluate(() => localStorage.getItem("rodakos.studio.draft.v2:quota_case") === null), "Original backup not cleaned up after successful restore");
    await page.evaluate(() => localStorage.clear());

    // Identical drafts left by a tab that restored another open tab's draft show as one entry.
    await page.evaluate(draft => {
      const entry = savedAt => JSON.stringify({
        version: 2, savedAt, wizStep: 5, experience: "guided",
        draft: { ...draft, product: "twin_node" }, selectedScenario: null,
      });
      localStorage.setItem("rodakos.studio.draft.v2:twin_a", entry(Date.now() - 2000));
      localStorage.setItem("rodakos.studio.draft.v2:twin_b", entry(Date.now() - 1000));
    }, baseDraft);
    await page.reload();
    await ui("#draftRestore").waitFor({ state: "visible" });
    check(await ui("#draftRestoreSelect").isHidden(), "Identical drafts listed twice");
    await ui("#btnDiscardDraft").click();
    check(await page.evaluate(() => !Object.keys(localStorage).some(k => k.includes("twin_"))), "Discard left a duplicate copy");
    check(await ui("#draftRestore").isHidden(), "Discarded duplicate surfaced again");

    // A custom draft saved by a build switches back to the saved product preset and disables __custom__.
    await preset("product:env_display_node");
    await step(5);
    await edit("#wizInputDeviceName", "Saved custom draft");
    mockBuildSaved = true;
    try {
      await ui("#btnWizCompile").click();
      await ui("#confirmAccept").click();
      await page.waitForResponse("**/api/bootstrap");
      await ready();
    } finally {
      mockBuildSaved = false;
    }
    check(await ui("#presetSelect").inputValue() === "product:env_display_node", "Build-saved draft did not switch preset selection");
    check(await ui("#draftBadge").isHidden(), "Draft badge stayed visible after build save");
    check(await ui('#presetSelect option[value="__custom__"]').isDisabled(), "Saved custom draft still selectable after build save");
    await ui("#btnHideConsoleInline").click();

    // A brand-new product saved by a build adopts the new preset once /api/bootstrap refreshes.
    await edit("#wizInputProductId", "studio_new_node");
    mockBuildSaved = true;
    mockNewProduct = "studio_new_node";
    try {
      await ui("#btnWizCompile").click();
      await ui("#confirmAccept").click();
      await page.waitForResponse("**/api/bootstrap");
      await ready();
    } finally {
      mockBuildSaved = false;
      mockNewProduct = null;
    }
    check(await ui("#presetSelect").inputValue() === "product:studio_new_node", "New build-saved product did not switch preset selection");
    check(await ui("#draftBadge").isHidden(), "Draft badge stayed visible after saving a new product");
    check(await ui('#presetSelect option[value="__custom__"]').isDisabled(), "New build-saved custom draft still selectable");
    await ui("#btnHideConsoleInline").click();

    // Existing product build-save refreshes bootstrap products while the build is still running.
    await preset("product:env_display_node");
    await step(5);
    await edit("#wizInputDeviceName", "Mid-build saved name");
    mockBuildSaved = true;
    mockRunningBuild = true;
    mockUpdatedDeviceName = "Mid-build saved name";
    let resolveRunningStream;
    finishRunningStream = new Promise(resolve => { resolveRunningStream = resolve; });
    try {
      await ui("#btnWizCompile").click();
      await ui("#confirmAccept").click();
      await page.waitForResponse("**/api/bootstrap");
      await ready();
      await preset("board:rymcu_bigsmart");
      await preset("product:env_display_node");
      check(await ui("#wizInputDeviceName").inputValue() === "Mid-build saved name", "Mid-build product snapshot was stale before build finished");
      const doneBoot = page.waitForResponse("**/api/bootstrap");
      resolveRunningStream({
        job_id: 99, state: "succeeded", action: "build", target: "env_display_node",
        elapsed_seconds: 2, return_code: 0, progress: { current: 1, total: 1, stage: "" },
        log_count: 1, artifact: null, logs: [],
      });
      await doneBoot;
      await ready();
    } finally {
      mockBuildSaved = false;
      mockRunningBuild = false;
      mockUpdatedDeviceName = null;
      finishRunningStream = null;
    }
    await ui("#btnHideConsoleInline").click();

    // Pending preset adoption retries across SSE frames if the initial /api/bootstrap fails.
    await edit("#wizInputProductId", "studio_retry_node");
    mockBuildSaved = true;
    mockRunningBuild = true;
    mockNewProduct = "studio_retry_node";
    failNextBootstrap = true;
    let resolveRetryStream;
    finishRunningStream = new Promise(resolve => { resolveRetryStream = resolve; });
    try {
      const failedBoot = page.waitForResponse(r => r.url().includes("/api/bootstrap") && r.status() === 500);
      await ui("#btnWizCompile").click();
      await ui("#confirmAccept").click();
      await failedBoot;
      const retryBoot = page.waitForResponse(r => r.url().includes("/api/bootstrap") && r.status() === 200);
      resolveRetryStream({
        job_id: 99, state: "succeeded", action: "build", target: "studio_retry_node",
        elapsed_seconds: 2, return_code: 0, progress: { current: 1, total: 1, stage: "" },
        log_count: 1, artifact: null, logs: [],
      });
      await retryBoot;
      await ready();
    } finally {
      mockBuildSaved = false;
      mockRunningBuild = false;
      mockNewProduct = null;
      failNextBootstrap = false;
      finishRunningStream = null;
    }
    check(await ui("#presetSelect").inputValue() === "product:studio_retry_node", "Pending preset adoption did not retry after transient bootstrap failure");
    check(await ui("#draftBadge").isHidden(), "Draft badge stayed visible after retried preset adoption");
    check(await ui('#presetSelect option[value="__custom__"]').isDisabled(), "Custom preset stayed enabled after retried preset adoption");
    await ui("#btnHideConsoleInline").click();

    await preset("board:rymcu_bigsmart");
    check(await ui('#presetSelect option[value="__custom__"]').isDisabled(), "Saved custom draft still selectable");
    await step(5);
    const bigsmartFlashRow = await ui("#wizFlashModes").evaluate(el => {
      const tops = [...el.querySelectorAll(".flash-mode-card")].map(c => Math.round(c.getBoundingClientRect().top));
      return tops.length === 5 && tops.every(t => Math.abs(t - tops[0]) <= 2) && el.scrollWidth <= el.clientWidth + 1;
    });
    check(bigsmartFlashRow, "BigSmart 5 wizard flash cards did not stay on one row");

    await ui("#btnModeGuided").click();
    await preset("product:env_display_node");
    await step(1);
    await page.setViewportSize({ width: 390, height: 844 });
    for (let n = 1; n <= 5; n++) {
      if (n > 1) await ui("#btnWizNext").click();
      const clipped = await ui(".topbar,.wizard-stage,.wizard-footer").evaluateAll(es => es.some(e => e.scrollWidth > e.clientWidth + 1));
      check(!clipped, "Narrow layout clipped at step " + n);
    }
    await ui("#btnModeExpert").click();
    await ui("[data-view=artifact]").click();
    check(await ui("#view-artifact").evaluate(el => el.scrollWidth <= el.clientWidth), "Narrow flash panel clipped");
    return "Studio UI checks passed";
  } finally {
    releaseOld();
    await page.evaluate(() => localStorage.clear()).catch(() => {});
    await page.unroute("**/api/**", intercept);
  }
}

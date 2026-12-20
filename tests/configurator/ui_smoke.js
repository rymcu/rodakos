// Run with playwright-cli run-code --filename after opening the local Studio.
async page => {
  const check = (condition, message) => {
    if (!condition) throw new Error(message);
  };
  const ui = selector => page.locator(selector);
  const step = n => ui('.wiz-step[data-step="' + n + '"]').click();
  const requests = [];
  let mockImage = false;
  let releaseOld;
  const delayed = new Promise(resolve => { releaseOld = resolve; });
  const intercept = async route => {
    const request = route.request();
    if (request.method() !== "POST") return route.continue();
    const path = new URL(request.url()).pathname;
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
    const cs = ui("#wizPeriphMount [data-lcd-field=cs]");
    await cs.fill("11");
    await cs.press("Tab");
    await ready();
    check(await ui("#wizPeriphMount [data-lcd-field=dc]:focus").count(), "Lost focus after Tab");
    check(await ui("#wizPeriphMount [aria-invalid=true]").count() === 2, "Missing conflict indicators");
    check(await ui("#btnQuickFlash").isDisabled(), "Invalid draft allows quick flash");
    await step(5);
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
    await ui("#btnBuildMenu").focus();
    await page.keyboard.press("ArrowDown");
    check(await ui("#btnValidate:focus").count(), "Build menu does not focus its first item");
    await page.keyboard.press("Escape");
    check(await ui("#buildMenu").isHidden() && await ui("#btnBuildMenu:focus").count(), "Escape does not close the build menu");
    await ui("[data-view=artifact]").click();
    await ui("[data-fmode=VerifyOnly]").click();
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
    await ui("[data-fmode=PreserveNvs]").click();
    await edit("#inputDeviceName", "New draft");
    check((await submit()).action === "build_and_flash", "Old image reused");
    mockImage = false;
    await preset("board:rymcu_bigsmart");
    check(!(await ui(".scenario-card.selected").count()), "Stale scenario");
    await ui("[data-view=dag]").click();
    const size = await ui(".dag-node text").first().evaluate(el => parseFloat(getComputedStyle(el).fontSize) * el.getScreenCTM().a);
    check(size >= 12, "Unreadable graph");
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

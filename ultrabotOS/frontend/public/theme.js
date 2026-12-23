// A separate blocking file, because the CSP forbids inline scripts and the
// chosen theme has to apply before the first paint.
(function () {
  try {
    var t = localStorage.getItem("ubos-theme");
    if (t === "light" || t === "dark") document.documentElement.dataset.theme = t;
  } catch (e) {
    /* storage blocked: follow the system theme */
  }
})();

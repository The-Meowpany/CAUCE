// The Meowpany theme switch, the same rule as meowpany-web: light unless the visitor picked dark.
// Load it inline in <head>, before the stylesheet paints, so nothing flashes. A button with
// [data-theme-toggle] flips the theme and remembers the choice.
(() => {
  const root = document.documentElement;
  let stored = null;
  try { stored = localStorage.getItem("theme"); } catch {}
  root.dataset.theme = stored === "dark" ? "dark" : "light";
  document.addEventListener("click", (event) => {
    const button = event.target instanceof Element && event.target.closest("[data-theme-toggle]");
    if (!button) return;
    const next = root.dataset.theme === "dark" ? "light" : "dark";
    root.dataset.theme = next;
    try { localStorage.setItem("theme", next); } catch {}
  });
})();

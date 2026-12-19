// The Meowpany footer: on phones the link columns start folded, so the footer does not run two
// screens of links; from the tablet width up they stay open and their titles stop being controls.
// The same behaviour as meowpany-web's Footer.astro. Load with <script src=".../footer.js" defer>.
(() => {
  const wide = window.matchMedia("(min-width: 641px)");
  const columns = document.querySelectorAll(".mp-footer [data-foot-column]");
  const sync = () => {
    for (const column of columns) {
      column.open = wide.matches;
      const summary = column.querySelector("summary");
      if (summary) summary.tabIndex = wide.matches ? -1 : 0;
    }
  };
  sync();
  wide.addEventListener("change", sync);
})();

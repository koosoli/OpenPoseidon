# Project website

Static single-page site for Open Poseidon Engine: plain HTML and CSS, a few lines of vanilla JS
for the gallery lightbox, system fonts, no third-party requests, no trackers.

- `index.html`, `style.css` - the page
- `assets/` - screenshots (webp, max 1600 px wide) from `docs/roadmap/publishing/public-files/screenshots/`

## Preview locally

    cd site
    python -m http.server 8080     # open http://localhost:8080

## Publish on GitHub Pages

Nothing is published automatically. Two options:

1. **Workflow (recommended):** in the repository go to Settings > Pages and set *Source* to
   *GitHub Actions*, then run *Actions > Deploy website to GitHub Pages > Run workflow*
   (`.github/workflows/pages.yml`, manual trigger only). It uploads `site/` and deploys it.
2. **Branch folder:** Settings > Pages > *Deploy from a branch*. GitHub only offers `/` or `/docs`,
   so `/site` is not selectable; use the workflow instead.

The workflow file must exist on the repository's default branch to appear in the Actions tab.

## Editing notes

- Only use images that are cleared for public use (the `public-files` folder).
- Do not add Bohemia Interactive logos or present ARMA / Operation Flashpoint as the project's brand;
  mention the game descriptively only. Keep the "independent community project" disclaimer.

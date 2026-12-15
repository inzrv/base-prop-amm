# Local documentation

[Docs Kit](https://github.com/inzrv/docs-kit) supplies Docusaurus and the
theme. This repository owns the pages in `docs/`, the logo in `docs/_static/`
and the navigation in `docs.config.js`.

## Preview with Docker

Run these commands from the repository root on the host. The first command
checks out the version of Docs Kit pinned by this project.

```sh
git submodule update --init third_party/docs-kit
docker compose up -d --build --wait docs
```

Open [the preview](http://127.0.0.1:3000/). To use another port, set
`DOCS_PORT` in `.env` and rerun the Compose command. The site listens on
the host's loopback interface. Stop it with `docker compose stop docs`.

Only the documentation site needs the submodule. The `docs` profile keeps
it out of a regular `docker compose up`.

## Edit the site

- Edit Markdown in `docs/` on the host or in the dev container. The preview
  refreshes on save. Use relative `.md` links and fenced `mermaid` diagrams.
- Add a page to `sidebar` in `docs.config.js` using its path relative to
  `docs/` without the extension. Use `navbar` for top-level shortcuts.
- Add a card to `docs/index.md` with a list item containing a link and a
  short description.

After changing `docs.config.js`, reload the settings from the host.

```sh
docker compose up -d --force-recreate --wait docs
```

## Validate changes

Run a production build to check links, images and heading anchors locally.

```sh
docker compose run --rm --build docs npm run build
```

The container reads the project files through read-only mounts. Dependencies
and build output stay inside Docker. Nothing is published.

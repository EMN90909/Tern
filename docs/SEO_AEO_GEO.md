# SEO, AEO and GEO fundamentals

Tern treats search visibility as a server-rendering and content-quality
problem. The first response contains meaningful page text, crawlable anchor
links, title, description, canonical URL and robots policy. Client libraries
are progressive enhancement and never the only source of content.

## Page contract

    let seo: Seo
    seo_init(&seo, "Tern", "Native web for Noqeri", "https://example.test/tern")
    seo_set_locale(&seo, "en-US")
    seo_set_social(&seo, "Noqeri", "https://example.test/og/tern.png", "summary_large_image")
    seo_set_json_ld(&seo, seo_webpage_json_ld("Tern", "Native web for Noqeri", "https://example.test/tern", "en-US"))
    let page: PageShell
    page_shell_init(&page, "en", seo.title, "<main><h1>Tern</h1><p>Native web for Noqeri.</p></main>")
    page.head = seo_head(&seo) + seo_hreflang("en-US", "https://example.test/tern")
    response_html(&response, 200, page_shell_html(&page))

Use seo_breadcrumb_json_ld, seo_organization_json_ld,
seo_local_business_json_ld, seo_faq_json_ld and seo_answer_json_ld only
when the visible page contains the corresponding information. Structured data
describes visible content; it is not a ranking shortcut.

## Discovery and localization

Expose ordinary routes for `robots.txt` and `sitemap.xml`:

    GET /robots.txt  -> seo_robots_txt("https://example.test/sitemap.xml")
    GET /sitemap.xml -> "<?xml version=\"1.0\"?><urlset ...>" + seo_sitemap_url(...)

For localized pages, emit reciprocal seo_hreflang links and keep the canonical
URL for each language version self-consistent. Keep sitemap entries canonical
and return stable 200, 3xx or 4xx statuses.

Crawler policy is explicit and server-rendered:

    GET /robots.txt -> seo_robots_txt_policy(true, "https://example.test/sitemap.xml")
    GET /private/robots.txt -> seo_robots_txt_policy(false, "")

Use disallow rules for private or account-only deployments. `robots.txt` is
advisory; authentication and authorization must still protect private
resources. `seo_llms_txt` can expose a concise discovery summary for answer
systems, but it is not an indexing or access-control mechanism.

## AEO/GEO content rules

- Put a concise, direct answer near the top of the page, followed by evidence,
  definitions, steps or examples.
- Use descriptive headings, real links and stable URLs; do not hide answers
  behind hydration or an animation.
- For geographic intent, publish specific service area, address, hours and
  contact facts and use seo_local_business_json_ld only when true.
- Preserve authorship, dates and source context for articles and claims.
- Do not generate doorway pages, keyword-stuffed variants, fake reviews or
  markup that disagrees with the visible page.

The helpers intentionally do not provide an AI-only tag or llms.txt switch.
Applications must JSON/XML/HTML-escape untrusted values before passing them to
the string helpers and should validate generated markup in CI.

// SPDX-License-Identifier: MIT
// Based on Aidoku/aidoku-rs examples/example-source, ae6485e3.
// Copyright (c) 2022-2025 Skittyblock
#![no_std]
use aidoku::{
    alloc::{String, Vec, vec}, imports::net::Request, prelude::*, Chapter, ContentRating,
    FilterValue, Listing, ListingProvider, Manga, MangaPageResult, MangaStatus, Page,
    PageContent, Result, Source, Viewer,
};

struct Books;

const BASE: &str = concat!("http://127.0.0.1:", env!("IUWP_BOOKS_PORT"));

fn get(path: &str) -> Result<String> {
    let response = Request::get(format!("{BASE}/{path}"))?.send()?;
    if response.status_code() != 200 {
        bail!("Expected an HTTP 200 response");
    }
    response.get_string()
}

impl Source for Books {
    fn new() -> Self { Books }

    fn get_search_manga_list(&self, query: Option<String>, page: i32, _: Vec<FilterValue>)
        -> Result<MangaPageResult>
    {
        if page > 1 { return Ok(MangaPageResult::default()); }
        let title = get("catalog")?;
        if let Some(query) = query {
            if !title.to_lowercase().contains(&query.to_lowercase()) {
                return Ok(MangaPageResult::default());
            }
        }
        Ok(MangaPageResult {
            entries: vec![Manga {
                key: "book".into(),
                title,
                cover: Some(format!("{BASE}/cover.png")),
                content_rating: ContentRating::Safe,
                ..Default::default()
            }],
            has_next_page: false,
        })
    }

    fn get_manga_update(&self, mut manga: Manga, needs_details: bool, needs_chapters: bool)
        -> Result<Manga>
    {
        let details = get("details")?;
        let Some((description, heading)) = details.split_once('\n') else {
            bail!("Missing chapter");
        };
        if needs_details {
            manga.description = Some(description.into());
            manga.authors = Some(vec!["iUWP".into()]);
            manga.status = MangaStatus::Completed;
            manga.content_rating = ContentRating::Safe;
            manga.viewer = Viewer::RightToLeft;
        }
        if needs_chapters {
            manga.chapters = Some(vec![Chapter {
                key: "chapter".into(),
                chapter_number: Some(1.0),
                title: Some(heading.into()),
                ..Default::default()
            }]);
        }
        Ok(manga)
    }

    fn get_page_list(&self, _: Manga, _: Chapter) -> Result<Vec<Page>> {
        let mut pages = Vec::new();
        for image in get("pages")?.lines() {
            if !matches!(image, "1.png" | "2.png") { bail!("Unexpected page"); }
            pages.push(Page {
                content: PageContent::url(format!("{BASE}/{image}")),
                ..Default::default()
            });
        }
        Ok(pages)
    }
}

impl ListingProvider for Books {
    fn get_manga_list(&self, _: Listing, page: i32) -> Result<MangaPageResult> {
        self.get_search_manga_list(None, page, Vec::new())
    }
}

register_source!(Books, ListingProvider);

//! The window: a tree of the file on the left, the selected node, the XML text or search hits on the right.

use std::path::{Path, PathBuf};

use eframe::egui::{self, Align, Color32, RichText, TextWrapMode, Ui};
use eframe::egui::collapsing_header::CollapsingState;

use crate::rbf::{self, Document, Element, Node, Stats};
use crate::view::{self, Hit, NodePath, NodeRef};

pub const APP_TITLE: &str = "g6menu";
const MAX_HITS: usize = 2000;
/// Tree levels open when a file is loaded.
const OPEN_LEVELS: usize = 2;

struct Loaded {
    path: PathBuf,
    bytes: usize,
    doc: Document,
    stats: Stats,
    xml_lines: Vec<String>,
    /// Changes with every load, so fold states of one file are not reused by the next.
    generation: u64,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Tab {
    Details,
    Xml,
    Search,
}

enum Action {
    Open(PathBuf),
    PickFile,
    ExportXml,
    Select(NodePath),
    /// Select, open every fold above it and scroll the tree to it.
    Reveal(NodePath),
}

pub struct App {
    loaded: Option<Loaded>,
    /// Why the last open failed: (file, reason).
    load_error: Option<(PathBuf, String)>,
    status: String,
    selected: NodePath,
    scroll_to_selected: bool,
    tab: Tab,
    query: String,
    searched: String,
    hits: Vec<Hit>,
    more_hits: bool,
    generation: u64,
}

fn node_id(generation: u64, path: &[usize]) -> egui::Id {
    egui::Id::new(("g6menu-node", generation, path))
}

impl App {
    pub fn new(cc: &eframe::CreationContext<'_>, start: Option<PathBuf>) -> App {
        let mut app = App {
            loaded: None,
            load_error: None,
            status: "Open a .zmt file, or drop one on the window.".into(),
            selected: Vec::new(),
            scroll_to_selected: false,
            tab: Tab::Details,
            query: String::new(),
            searched: String::new(),
            hits: Vec::new(),
            more_hits: false,
            generation: 0,
        };
        if let Some(path) = start {
            app.open(&cc.egui_ctx, &path);
        }
        app
    }

    fn open(&mut self, ctx: &egui::Context, path: &Path) {
        let result = crate::read_file(path).and_then(|bytes| rbf::parse(&bytes).map(|doc| (bytes.len(), doc)).map_err(|e| e.to_string()));
        match result {
            Ok((bytes, doc)) => {
                self.generation += 1;
                let stats = rbf::stats(&doc);
                // Split again at line breaks inside text, so every row of the XML tab is one line high.
                let xml_lines = rbf::to_xml(&doc).lines().map(str::to_owned).collect();
                self.status = format!("Opened {}", path.display());
                self.loaded = Some(Loaded { path: path.to_path_buf(), bytes, doc, stats, xml_lines, generation: self.generation });
                self.load_error = None;
                self.selected.clear();
                self.searched.clear();
                self.hits.clear();
                self.more_hits = false;
                if self.tab == Tab::Search {
                    self.tab = Tab::Details;
                }
                let name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
                ctx.send_viewport_cmd(egui::ViewportCommand::Title(format!("{name} - {APP_TITLE}")));
            }
            Err(e) => {
                self.status = format!("Could not open {}: {e}", path.display());
                self.load_error = Some((path.to_path_buf(), e));
            }
        }
    }

    fn export_xml(&mut self) {
        let Some(loaded) = &self.loaded else {
            return;
        };
        let suggested = loaded.path.file_stem().map(|s| format!("{}.xml", s.to_string_lossy())).unwrap_or_else(|| "menu.xml".into());
        let Some(out) = rfd::FileDialog::new().set_file_name(suggested).add_filter("XML", &["xml"]).save_file() else {
            return;
        };
        let mut text = loaded.xml_lines.join("\n");
        text.push('\n');
        self.status = match std::fs::write(&out, text) {
            Ok(()) => format!("Wrote {}", out.display()),
            Err(e) => format!("Could not write {}: {e}", out.display()),
        };
    }

    fn run_search(&mut self) {
        if self.query == self.searched {
            return;
        }
        self.searched = self.query.clone();
        match &self.loaded {
            Some(loaded) => (self.hits, self.more_hits) = view::search(&loaded.doc.root, &self.query, MAX_HITS),
            None => {
                self.hits.clear();
                self.more_hits = false;
            }
        }
    }

    fn apply(&mut self, ctx: &egui::Context, action: Action) {
        match action {
            Action::Open(path) => self.open(ctx, &path),
            Action::PickFile => {
                let picked = rfd::FileDialog::new().add_filter("Menu file (RBF0)", &["zmt", "rbf"]).add_filter("All files", &["*"]).pick_file();
                if let Some(path) = picked {
                    self.open(ctx, &path);
                }
            }
            Action::ExportXml => self.export_xml(),
            Action::Select(path) => {
                self.selected = path;
                if self.tab == Tab::Xml {
                    self.tab = Tab::Details;
                }
            }
            Action::Reveal(path) => {
                for end in 0..path.len() {
                    let mut state = CollapsingState::load_with_default_open(ctx, node_id(self.generation, &path[..end]), true);
                    state.set_open(true);
                    state.store(ctx);
                }
                self.selected = path;
                self.scroll_to_selected = true;
            }
        }
    }

    fn top_bar(&mut self, ui: &mut Ui, actions: &mut Vec<Action>) {
        ui.add_space(4.0);
        ui.horizontal(|ui| {
            if ui.button("Open…").clicked() {
                actions.push(Action::PickFile);
            }
            if ui.add_enabled(self.loaded.is_some(), egui::Button::new("Export XML…")).on_hover_text("Readable XML. Value types are not kept, so it cannot be turned back into a menu file.").clicked() {
                actions.push(Action::ExportXml);
            }
            ui.separator();
            ui.label("Find");
            let edit = ui.add(egui::TextEdit::singleline(&mut self.query).desired_width(240.0).hint_text("name, value or text"));
            if edit.changed() && !self.query.trim().is_empty() {
                self.tab = Tab::Search;
            }
            ui.separator();
            ui.selectable_value(&mut self.tab, Tab::Details, "Details");
            ui.selectable_value(&mut self.tab, Tab::Xml, "XML");
            let label = if self.searched.trim().is_empty() {
                "Search".to_string()
            } else {
                format!("Search ({}{})", self.hits.len(), if self.more_hits { "+" } else { "" })
            };
            ui.selectable_value(&mut self.tab, Tab::Search, label);
        });
        if let Some(loaded) = &self.loaded {
            let s = &loaded.stats;
            let version = match loaded.doc.version {
                Some(v) => format!("version {v}"),
                None => "legacy form".into(),
            };
            ui.horizontal_wrapped(|ui| {
                ui.strong(loaded.path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default());
                ui.weak(format!(
                    "root {}   {} bytes   RBF0 {version}   {} elements, {} attributes, {} values, {} texts   depth {}",
                    loaded.doc.root.name, loaded.bytes, s.elements, s.attributes, s.values, s.texts, s.max_depth
                ));
            });
        }
        ui.add_space(4.0);
    }

    fn details(&self, ui: &mut Ui, loaded: &Loaded, actions: &mut Vec<Action>) {
        let root = &loaded.doc.root;
        let Some(node) = view::resolve(root, &self.selected) else {
            ui.weak("Nothing selected.");
            return;
        };
        ui.horizontal_wrapped(|ui| {
            let crumbs = view::breadcrumb(root, &self.selected);
            for (depth, name) in crumbs.iter().enumerate() {
                if depth > 0 {
                    ui.weak("›");
                }
                if depth + 1 == crumbs.len() {
                    ui.strong(name);
                } else if ui.link(name).clicked() {
                    actions.push(Action::Reveal(self.selected[..depth].to_vec()));
                }
            }
        });
        ui.separator();
        match node {
            NodeRef::Element(el) => self.element_details(ui, el, actions),
            NodeRef::Value(v) => {
                egui::Grid::new("value").num_columns(2).spacing([16.0, 6.0]).show(ui, |ui| {
                    field(ui, "Name", &v.name);
                    field(ui, "Type", v.kind.label());
                    field(ui, "Value", &v.display());
                    field(ui, "Stored bytes", &hex(&v.raw));
                });
            }
            NodeRef::Text(data) => {
                egui::Grid::new("text").num_columns(2).spacing([16.0, 6.0]).show(ui, |ui| {
                    field(ui, "Text", &rbf::text_of(data));
                    field(ui, "Stored bytes", &data.len().to_string());
                });
            }
        }
    }

    fn element_details(&self, ui: &mut Ui, el: &Element, actions: &mut Vec<Action>) {
        let row = view::element_row(el);
        ui.heading(&row.title);
        if el.pad != (0, 0) {
            ui.weak(format!("element pad words {}, {}", el.pad.0, el.pad.1));
        }
        if !el.attrs.is_empty() {
            ui.add_space(8.0);
            ui.strong("Attributes");
            egui::Grid::new("attrs").num_columns(3).striped(true).spacing([16.0, 4.0]).show(ui, |ui| {
                for a in &el.attrs {
                    ui.label(&a.name);
                    ui.weak(a.kind.label());
                    ui.label(a.display());
                    ui.end_row();
                }
            });
        }
        if let Some(text) = el.only_text() {
            ui.add_space(8.0);
            ui.strong("Text");
            ui.label(text);
            return;
        }
        // Children with a plain value first (the element's properties), then the nested elements.
        let is_property = |c: &Node| match c {
            Node::Element(e) => view::is_leaf(e) && e.attrs.is_empty(),
            Node::Value(_) | Node::Text(_) => true,
        };
        if el.children.iter().any(is_property) {
            ui.add_space(8.0);
            ui.strong("Properties");
            egui::Grid::new("props").num_columns(3).striped(true).spacing([16.0, 4.0]).show(ui, |ui| {
                for (i, c) in el.children.iter().enumerate().filter(|(_, c)| is_property(c)) {
                    let (name, kind, value) = match c {
                        Node::Element(e) => (e.name.as_str(), if e.children.is_empty() { "empty" } else { "text" }, e.only_text().unwrap_or_default()),
                        Node::Value(v) => (v.name.as_str(), v.kind.label(), v.display()),
                        Node::Text(t) => ("(text)", "text", rbf::text_of(t)),
                    };
                    if ui.link(name).clicked() {
                        actions.push(Action::Reveal(child_path(&self.selected, i)));
                    }
                    ui.weak(kind);
                    ui.label(value);
                    ui.end_row();
                }
            });
        }
        if el.children.iter().any(|c| !is_property(c)) {
            ui.add_space(8.0);
            ui.strong("Child elements");
            for (i, c) in el.children.iter().enumerate() {
                let Node::Element(e) = c else { continue };
                if is_property(c) {
                    continue;
                }
                let row = view::element_row(e);
                ui.horizontal(|ui| {
                    if ui.link(&row.title).clicked() {
                        actions.push(Action::Reveal(child_path(&self.selected, i)));
                    }
                    ui.weak(&row.hint);
                });
            }
        }
    }

    fn xml_tab(&self, ui: &mut Ui, loaded: &Loaded) {
        let row_height = ui.text_style_height(&egui::TextStyle::Monospace);
        ui.style_mut().wrap_mode = Some(TextWrapMode::Extend);
        egui::ScrollArea::both().auto_shrink([false, false]).show_rows(ui, row_height, loaded.xml_lines.len(), |ui, rows| {
            for line in &loaded.xml_lines[rows] {
                ui.label(RichText::new(line).monospace());
            }
        });
    }

    fn search_tab(&self, ui: &mut Ui, actions: &mut Vec<Action>) {
        if self.searched.trim().is_empty() {
            ui.weak("Type in the Find box to search names, values and text.");
            return;
        }
        if self.hits.is_empty() {
            ui.weak(format!("Nothing contains '{}'.", self.searched.trim()));
            return;
        }
        if self.more_hits {
            ui.weak(format!("Showing the first {MAX_HITS} hits."));
        }
        let row_height = ui.spacing().interact_size.y;
        ui.style_mut().wrap_mode = Some(TextWrapMode::Extend);
        egui::ScrollArea::both().auto_shrink([false, false]).show_rows(ui, row_height, self.hits.len(), |ui, rows| {
            for hit in &self.hits[rows] {
                if ui.selectable_label(hit.path == self.selected, hit.text.as_str()).clicked() {
                    actions.push(Action::Reveal(hit.path.clone()));
                }
            }
        });
    }
}

fn child_path(parent: &[usize], index: usize) -> NodePath {
    let mut path = parent.to_vec();
    path.push(index);
    path
}

fn field(ui: &mut Ui, name: &str, value: &str) {
    ui.weak(name);
    ui.label(value);
    ui.end_row();
}

fn hex(bytes: &[u8]) -> String {
    const SHOWN: usize = 64;
    let mut s: String = bytes.iter().take(SHOWN).map(|b| format!("{b:02x} ")).collect();
    if bytes.len() > SHOWN {
        s.push_str(&format!("… ({} bytes)", bytes.len()));
    }
    s.trim_end().to_string()
}

struct TreeView<'a> {
    generation: u64,
    selected: &'a [usize],
    scroll_to_selected: &'a mut bool,
    actions: &'a mut Vec<Action>,
}

impl TreeView<'_> {
    fn row(&mut self, ui: &mut Ui, path: &NodePath, row: &view::Row) {
        let selected = self.selected == path.as_slice();
        let response = ui.selectable_label(selected, row.title.as_str());
        if !row.hint.is_empty() {
            ui.label(RichText::new(&row.hint).color(hint_color(ui)));
        }
        if response.clicked() {
            self.actions.push(Action::Select(path.clone()));
        }
        if selected && *self.scroll_to_selected {
            response.scroll_to_me(Some(Align::Center));
            *self.scroll_to_selected = false;
        }
    }

    /// A row without a fold arrow, indented to line up with the titles of folding rows.
    fn leaf(&mut self, ui: &mut Ui, path: &NodePath, row: &view::Row) {
        ui.horizontal(|ui| {
            ui.add_space(ui.spacing().indent);
            self.row(ui, path, row);
        });
    }

    fn element(&mut self, ui: &mut Ui, el: &Element, path: &mut NodePath) {
        let row = view::element_row(el);
        if view::is_leaf(el) {
            self.leaf(ui, path, &row);
            return;
        }
        let id = node_id(self.generation, path);
        let state = CollapsingState::load_with_default_open(ui.ctx(), id, path.len() < OPEN_LEVELS);
        let header = state.show_header(ui, |ui| self.row(ui, path, &row));
        header.body(|ui| {
            for (i, child) in el.children.iter().enumerate() {
                path.push(i);
                match child {
                    Node::Element(e) => self.element(ui, e, path),
                    Node::Value(v) => self.leaf(ui, path, &view::value_row(v)),
                    Node::Text(t) => self.leaf(ui, path, &view::text_row(t)),
                }
                path.pop();
            }
        });
    }
}

fn hint_color(ui: &Ui) -> Color32 {
    ui.visuals().weak_text_color()
}

impl eframe::App for App {
    fn ui(&mut self, root: &mut Ui, _frame: &mut eframe::Frame) {
        let ctx = root.ctx().clone();
        let mut actions: Vec<Action> = Vec::new();
        let dropped: Vec<PathBuf> = ctx.input(|i| i.raw.dropped_files.iter().map(|f| f.path().to_path_buf()).collect());
        if let Some(path) = dropped.into_iter().next() {
            actions.push(Action::Open(path));
        }
        self.run_search();

        egui::Panel::top("bar").show(root, |ui| self.top_bar(ui, &mut actions));
        egui::Panel::bottom("status").show(root, |ui| {
            ui.horizontal(|ui| {
                ui.weak(&self.status);
            });
        });

        if let Some(loaded) = &self.loaded {
            egui::Panel::left("tree").default_size(520.0).min_size(240.0).resizable(true).show(root, |ui| {
                ui.style_mut().wrap_mode = Some(TextWrapMode::Extend);
                egui::ScrollArea::both().auto_shrink([false, false]).show(ui, |ui| {
                    let mut tree = TreeView {
                        generation: loaded.generation,
                        selected: &self.selected,
                        scroll_to_selected: &mut self.scroll_to_selected,
                        actions: &mut actions,
                    };
                    tree.element(ui, &loaded.doc.root, &mut Vec::new());
                });
            });
        }

        egui::CentralPanel::default().show(root, |ui| {
            if let Some((path, why)) = &self.load_error {
                ui.colored_label(ui.visuals().error_fg_color, format!("Could not open {}", path.display()));
                ui.label(why);
                ui.separator();
            }
            let Some(loaded) = &self.loaded else {
                ui.add_space(24.0);
                ui.heading("No file open");
                ui.label("Open a .zmt menu file (RBF0 binary XML), or drop one on the window.");
                return;
            };
            match self.tab {
                Tab::Details => {
                    egui::ScrollArea::both().auto_shrink([false, false]).show(ui, |ui| self.details(ui, loaded, &mut actions));
                }
                Tab::Xml => self.xml_tab(ui, loaded),
                Tab::Search => self.search_tab(ui, &mut actions),
            }
        });

        for action in actions {
            self.apply(&ctx, action);
        }
    }
}

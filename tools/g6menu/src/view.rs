//! What the window shows for a node: row texts, paths and search. Pure functions over the parsed document.

use crate::rbf::{Element, Node, Value, text_of};

/// Child indexes from the root element down to a node.
pub type NodePath = Vec<usize>;

const HINT_CHARS: usize = 120;
/// Children whose text names their element in the tree row.
const NAMING_CHILDREN: [&str; 4] = ["Name", "ID", "Id", "SymbolName"];

#[derive(Debug, Clone, Copy)]
pub enum NodeRef<'a> {
    Element(&'a Element),
    Value(&'a Value),
    Text(&'a [u8]),
}

pub fn resolve<'a>(root: &'a Element, path: &[usize]) -> Option<NodeRef<'a>> {
    let mut at = NodeRef::Element(root);
    for &i in path {
        let NodeRef::Element(el) = at else {
            return None;
        };
        at = match el.children.get(i)? {
            Node::Element(e) => NodeRef::Element(e),
            Node::Value(v) => NodeRef::Value(v),
            Node::Text(t) => NodeRef::Text(t),
        };
    }
    Some(at)
}

/// An element drawn as one row without a fold arrow: it has no children, or only its text.
pub fn is_leaf(el: &Element) -> bool {
    el.children.is_empty() || matches!(el.children.as_slice(), [Node::Text(_)])
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Row {
    /// The node's name, with its `type` attribute when it has one (`Item : UIScreen`).
    pub title: String,
    /// Dimmed text after the title: other attributes, the value, or the naming child.
    pub hint: String,
}

impl Row {
    pub fn joined(&self) -> String {
        if self.hint.is_empty() { self.title.clone() } else { format!("{} {}", self.title, self.hint) }
    }
}

fn clip(s: String) -> String {
    if s.chars().count() <= HINT_CHARS {
        return s;
    }
    let mut out: String = s.chars().take(HINT_CHARS).collect();
    out.push('…');
    out
}

fn one_line(s: &str) -> String {
    s.replace(['\r', '\n', '\t'], " ")
}

pub fn element_row(el: &Element) -> Row {
    let title = match el.attr("type") {
        Some(t) => format!("{} : {}", el.name, t.display()),
        None => el.name.clone(),
    };
    let mut parts: Vec<String> = el.attrs.iter().filter(|a| a.name != "type").map(|a| format!("{}={}", a.name, a.display())).collect();
    if let Some(text) = el.only_text() {
        parts.push(format!("= {text}"));
    } else {
        for name in NAMING_CHILDREN {
            if let Some(text) = el.child_text(name) {
                parts.push(format!("{name}={text}"));
                break;
            }
        }
    }
    Row { title, hint: clip(one_line(&parts.join("  "))) }
}

pub fn value_row(v: &Value) -> Row {
    Row { title: v.name.clone(), hint: clip(one_line(&format!("= {}  ({})", v.display(), v.kind.label()))) }
}

pub fn text_row(data: &[u8]) -> Row {
    Row { title: "(text)".into(), hint: clip(one_line(&text_of(data))) }
}

pub fn node_row(node: NodeRef<'_>) -> Row {
    match node {
        NodeRef::Element(e) => element_row(e),
        NodeRef::Value(v) => value_row(v),
        NodeRef::Text(t) => text_row(t),
    }
}

/// Titles from the root down to the node at `path` (the root's first).
pub fn breadcrumb(root: &Element, path: &[usize]) -> Vec<String> {
    let mut out = vec![element_row(root).title];
    for end in 1..=path.len() {
        match resolve(root, &path[..end]) {
            Some(node) => out.push(node_row(node).title),
            None => break,
        }
    }
    out
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Hit {
    pub path: NodePath,
    pub text: String,
}

/// Nodes whose name, attributes, value or text contain `needle` (ASCII case ignored), in file order.
/// Returns at most `limit` hits and whether more exist.
pub fn search(root: &Element, needle: &str, limit: usize) -> (Vec<Hit>, bool) {
    fn has(hay: &str, needle: &str) -> bool {
        hay.to_ascii_lowercase().contains(needle)
    }
    fn element_matches(el: &Element, needle: &str) -> bool {
        has(&el.name, needle)
            || el.attrs.iter().any(|a| has(&a.name, needle) || has(&a.display(), needle))
            || el.only_text().is_some_and(|t| has(&t, needle))
    }
    fn add(path: &NodePath, row: Row, limit: usize, hits: &mut Vec<Hit>, more: &mut bool) {
        if hits.len() < limit {
            hits.push(Hit { path: path.clone(), text: row.joined() });
        } else {
            *more = true;
        }
    }
    fn rec(el: &Element, path: &mut NodePath, needle: &str, limit: usize, hits: &mut Vec<Hit>, more: &mut bool) {
        if element_matches(el, needle) {
            add(path, element_row(el), limit, hits, more);
        }
        if is_leaf(el) {
            return;
        }
        for (i, c) in el.children.iter().enumerate() {
            if *more {
                return;
            }
            path.push(i);
            match c {
                Node::Element(e) => rec(e, path, needle, limit, hits, more),
                Node::Value(v) if has(&v.name, needle) || has(&v.display(), needle) => add(path, value_row(v), limit, hits, more),
                Node::Text(t) if has(&text_of(t), needle) => add(path, text_row(t), limit, hits, more),
                _ => {}
            }
            path.pop();
        }
    }
    let needle = needle.trim().to_ascii_lowercase();
    let mut hits = Vec::new();
    let mut more = false;
    if !needle.is_empty() {
        rec(root, &mut Vec::new(), &needle, limit, &mut hits, &mut more);
    }
    (hits, more)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::rbf::ValueKind;

    fn text_el(name: &str, text: &str) -> Node {
        let mut data = text.as_bytes().to_vec();
        data.push(0);
        Node::Element(Element { name: name.into(), children: vec![Node::Text(data)], ..Default::default() })
    }

    fn string(name: &str, v: &str) -> Value {
        Value { name: name.into(), kind: ValueKind::String, raw: v.as_bytes().to_vec() }
    }

    /// `<Screen><Name>PAUSE</Name><Children><Item type="UIText" key="a"><RawText>Resume</RawText></Item>
    /// <maxWidth value="242.0"/></Children></Screen>`
    fn tree() -> Element {
        let item = Element {
            name: "Item".into(),
            attrs: vec![string("type", "UIText"), string("key", "a")],
            children: vec![text_el("RawText", "Resume")],
            ..Default::default()
        };
        let width = Value { name: "maxWidth".into(), kind: ValueKind::Float, raw: 242.0f64.to_le_bytes().to_vec() };
        let children = Element { name: "Children".into(), children: vec![Node::Element(item), Node::Value(width)], ..Default::default() };
        Element { name: "Screen".into(), children: vec![text_el("Name", "PAUSE"), Node::Element(children)], ..Default::default() }
    }

    #[test]
    fn rows_name_the_node() {
        let root = tree();
        assert_eq!(element_row(&root), Row { title: "Screen".into(), hint: "Name=PAUSE".into() });
        let NodeRef::Element(item) = resolve(&root, &[1, 0]).unwrap() else { panic!() };
        assert_eq!(element_row(item), Row { title: "Item : UIText".into(), hint: "key=a".into() });
        let NodeRef::Element(name) = resolve(&root, &[0]).unwrap() else { panic!() };
        assert!(is_leaf(name) && !is_leaf(item));
        assert_eq!(element_row(name).joined(), "Name = PAUSE");
        let NodeRef::Value(w) = resolve(&root, &[1, 1]).unwrap() else { panic!() };
        assert_eq!(value_row(w).joined(), "maxWidth = 242.0  (float)");
        assert!(resolve(&root, &[1, 2]).is_none());
        assert!(resolve(&root, &[1, 1, 0]).is_none());
        assert_eq!(breadcrumb(&root, &[1, 0, 0]), ["Screen", "Children", "Item : UIText", "RawText"]);
    }

    #[test]
    fn long_hints_are_cut_at_a_character() {
        let el = Element { name: "T".into(), children: vec![Node::Text("é".repeat(300).into_bytes())], ..Default::default() };
        let hint = element_row(&el).hint;
        assert_eq!(hint.chars().count(), HINT_CHARS + 1);
        assert!(hint.ends_with('…'));
    }

    #[test]
    fn search_finds_names_values_and_text() {
        let root = tree();
        let paths = |needle: &str| search(&root, needle, 10).0.into_iter().map(|h| h.path).collect::<Vec<_>>();
        assert_eq!(paths("uitext"), [vec![1, 0]]);
        assert_eq!(paths("resume"), [vec![1, 0, 0]]);
        assert_eq!(paths("242"), [vec![1, 1]]);
        assert_eq!(paths("PAUSE"), [vec![0]]);
        assert!(paths("  ").is_empty());
        assert!(paths("nothing").is_empty());
        let (hits, more) = search(&root, "e", 2);
        assert_eq!((hits.len(), more), (2, true));
    }
}

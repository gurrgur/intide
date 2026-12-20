//! Minimal mutable XML tree preserving comments, attribute order and text,
//! with ElementTree-like path lookups (`a/b[@k='v']`). Enough to edit labwc's
//! rc.xml without disturbing what users wrote by hand.

use quick_xml::events::{BytesStart, Event};
use quick_xml::Reader;

#[derive(Clone, Debug, PartialEq)]
pub enum Node {
    Element(Element),
    Text(String),
    Comment(String),
    /// Processing instructions and other markup, written back verbatim.
    Raw(String),
}

#[derive(Clone, Debug, PartialEq, Default)]
pub struct Element {
    pub name: String,
    pub attrs: Vec<(String, String)>,
    pub children: Vec<Node>,
}

#[derive(Debug)]
pub struct ParseError(pub String);

impl std::fmt::Display for ParseError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for ParseError {}

/// One path step: a tag name (or `*`) with optional `[@attr]` / `[@attr='value']`.
struct Step<'a> {
    tag: &'a str,
    attr: Option<(&'a str, Option<&'a str>)>,
}

fn parse_path(path: &str) -> Vec<Step<'_>> {
    path.split('/')
        .filter(|s| !s.is_empty())
        .map(|seg| match seg.find('[') {
            Some(i) => {
                let tag = &seg[..i];
                let pred = seg[i + 1..].trim_end_matches(']').trim_start_matches('@');
                let attr = match pred.split_once('=') {
                    Some((k, v)) => (k, Some(v.trim_matches(|c| c == '\'' || c == '"'))),
                    None => (pred, None),
                };
                Step { tag, attr: Some(attr) }
            }
            None => Step { tag: seg, attr: None },
        })
        .collect()
}

impl Step<'_> {
    fn matches(&self, e: &Element) -> bool {
        (self.tag == "*" || e.name == self.tag)
            && match self.attr {
                None => true,
                Some((k, None)) => e.attr(k).is_some(),
                Some((k, Some(v))) => e.attr(k) == Some(v),
            }
    }
}

impl Element {
    pub fn new(name: &str) -> Element {
        Element { name: name.to_owned(), ..Default::default() }
    }

    pub fn with_attrs(name: &str, attrs: &[(&str, &str)]) -> Element {
        Element {
            name: name.to_owned(),
            attrs: attrs.iter().map(|(k, v)| (k.to_string(), v.to_string())).collect(),
            children: Vec::new(),
        }
    }

    pub fn attr(&self, name: &str) -> Option<&str> {
        self.attrs.iter().find(|(k, _)| k == name).map(|(_, v)| v.as_str())
    }

    pub fn set_attr(&mut self, name: &str, value: &str) {
        match self.attrs.iter_mut().find(|(k, _)| k == name) {
            Some(slot) => slot.1 = value.to_owned(),
            None => self.attrs.push((name.to_owned(), value.to_owned())),
        }
    }

    pub fn remove_attr(&mut self, name: &str) -> bool {
        let before = self.attrs.len();
        self.attrs.retain(|(k, _)| k != name);
        before != self.attrs.len()
    }

    /// Child elements in document order.
    pub fn elements(&self) -> impl Iterator<Item = &Element> {
        self.children.iter().filter_map(|n| match n {
            Node::Element(e) => Some(e),
            _ => None,
        })
    }

    pub fn elements_mut(&mut self) -> impl Iterator<Item = &mut Element> {
        self.children.iter_mut().filter_map(|n| match n {
            Node::Element(e) => Some(e),
            _ => None,
        })
    }

    /// ElementTree `.text`: the text before the first child node.
    pub fn text(&self) -> Option<String> {
        let mut out = String::new();
        let mut any = false;
        for node in &self.children {
            match node {
                Node::Text(t) => {
                    out.push_str(t);
                    any = true;
                }
                _ => break,
            }
        }
        any.then_some(out)
    }

    /// Replace the leading text (ElementTree `.text = value`).
    pub fn set_text(&mut self, value: &str) {
        let leading = self.children.iter().take_while(|n| matches!(n, Node::Text(_))).count();
        self.children.drain(..leading);
        self.children.insert(0, Node::Text(value.to_owned()));
    }

    /// Text of the first child matching `path`, like ElementTree `findtext`.
    pub fn find_text(&self, path: &str) -> Option<String> {
        self.find(path).map(|e| e.text().unwrap_or_default())
    }

    pub fn find(&self, path: &str) -> Option<&Element> {
        self.find_all(path).into_iter().next()
    }

    pub fn find_all(&self, path: &str) -> Vec<&Element> {
        let steps = parse_path(path);
        let mut current: Vec<&Element> = vec![self];
        for step in &steps {
            current = current
                .into_iter()
                .flat_map(|e| e.elements().filter(|c| step.matches(c)))
                .collect();
        }
        current
    }

    pub fn find_mut(&mut self, path: &str) -> Option<&mut Element> {
        fn walk<'e>(e: &'e mut Element, steps: &[Step<'_>]) -> Option<&'e mut Element> {
            let Some((first, rest)) = steps.split_first() else { return Some(e) };
            for child in e.elements_mut() {
                if first.matches(child) {
                    if rest.is_empty() {
                        return Some(child);
                    }
                    // Descend; ElementTree searches every matching branch.
                    if child.find(&render_steps(rest)).is_some() {
                        return walk(child, rest);
                    }
                }
            }
            None
        }
        let steps = parse_path(path);
        walk(self, &steps)
    }

    /// Index into `children` of the first child element matching one step.
    pub fn position(&self, step: &str) -> Option<usize> {
        let step = &parse_path(step)[0];
        self.children.iter().position(|n| matches!(n, Node::Element(e) if step.matches(e)))
    }

    /// Append a child element and return it.
    pub fn push(&mut self, element: Element) -> &mut Element {
        self.children.push(Node::Element(element));
        match self.children.last_mut() {
            Some(Node::Element(e)) => e,
            _ => unreachable!(),
        }
    }

    /// ElementTree `SubElement`: append `<name attrs/>`.
    pub fn sub(&mut self, name: &str, attrs: &[(&str, &str)]) -> &mut Element {
        self.push(Element::with_attrs(name, attrs))
    }

    /// Existing child for a single step, or a newly appended one.
    pub fn child_or_insert(&mut self, name: &str) -> &mut Element {
        let index = match self.position(name) {
            Some(i) => i,
            None => {
                self.children.push(Node::Element(Element::new(name)));
                self.children.len() - 1
            }
        };
        match &mut self.children[index] {
            Node::Element(e) => e,
            _ => unreachable!(),
        }
    }

    /// Remove every child element for which `f` is true; returns how many.
    pub fn remove_where(&mut self, mut f: impl FnMut(&Element) -> bool) -> usize {
        let before = self.children.len();
        self.children.retain(|n| !matches!(n, Node::Element(e) if f(e)));
        before - self.children.len()
    }

    /// Visit this element and all descendants.
    pub fn descendants(&self) -> Vec<&Element> {
        let mut out = vec![self];
        let mut i = 0;
        while i < out.len() {
            let e = out[i];
            out.extend(e.elements());
            i += 1;
        }
        out
    }

    /// Whether this element or a descendant holds a comment whose trimmed text is `text`.
    pub fn has_comment(&self, text: &str) -> bool {
        self.descendants().iter().any(|e| {
            e.children.iter().any(|n| matches!(n, Node::Comment(c) if c.trim() == text))
        })
    }

    pub fn parse(source: &[u8]) -> Result<Element, ParseError> {
        let mut reader = Reader::from_reader(source);
        reader.config_mut().trim_text(false);
        let mut stack: Vec<Element> = Vec::new();
        let mut root: Option<Element> = None;
        let mut buf = Vec::new();
        let err = |e: &dyn std::fmt::Display, pos: u64| ParseError(format!("{e} at byte {pos}"));
        loop {
            let pos = reader.buffer_position();
            let event = reader.read_event_into(&mut buf).map_err(|e| err(&e, pos))?;
            let node = match event {
                Event::Start(start) => {
                    stack.push(start_element(&start).map_err(|e| err(&e, pos))?);
                    buf.clear();
                    continue;
                }
                Event::Empty(start) => Node::Element(start_element(&start).map_err(|e| err(&e, pos))?),
                Event::End(_) => {
                    let done = stack.pop().ok_or_else(|| ParseError("unbalanced end tag".into()))?;
                    Node::Element(done)
                }
                Event::Text(text) => {
                    Node::Text(text.decode().map_err(|e| err(&e, pos))?.into_owned())
                }
                Event::GeneralRef(r) => {
                    let name = r.decode().map_err(|e| err(&e, pos))?;
                    let text = match name.as_ref() {
                        "amp" => "&".to_owned(),
                        "lt" => "<".to_owned(),
                        "gt" => ">".to_owned(),
                        "quot" => "\"".to_owned(),
                        "apos" => "'".to_owned(),
                        n if n.starts_with("#x") => u32::from_str_radix(&n[2..], 16)
                            .ok()
                            .and_then(char::from_u32)
                            .map(String::from)
                            .ok_or_else(|| ParseError(format!("bad character reference &{n};")))?,
                        n if n.starts_with('#') => n[1..]
                            .parse::<u32>()
                            .ok()
                            .and_then(char::from_u32)
                            .map(String::from)
                            .ok_or_else(|| ParseError(format!("bad character reference &{n};")))?,
                        n => return Err(ParseError(format!("undefined entity &{n};"))),
                    };
                    Node::Text(text)
                }
                Event::CData(data) => Node::Text(String::from_utf8_lossy(&data).into_owned()),
                Event::Comment(c) => Node::Comment(String::from_utf8_lossy(&c).into_owned()),
                Event::PI(pi) => Node::Raw(format!("<?{}?>", String::from_utf8_lossy(&pi))),
                Event::Decl(_) | Event::DocType(_) => {
                    buf.clear();
                    continue;
                }
                Event::Eof => break,
            };
            buf.clear();
            match stack.last_mut() {
                Some(parent) => {
                    // Merge adjacent text (entity references split it).
                    if let (Node::Text(t), Some(Node::Text(prev))) = (&node, parent.children.last_mut()) {
                        prev.push_str(t);
                    } else {
                        parent.children.push(node);
                    }
                }
                None => match node {
                    Node::Element(e) if root.is_none() => root = Some(e),
                    Node::Element(_) => return Err(ParseError("junk after document element".into())),
                    Node::Text(t) if t.trim().is_empty() => {}
                    Node::Text(_) => return Err(ParseError("text outside the document element".into())),
                    _ => {} // top-level comments/PIs are dropped, as ElementTree does
                },
            }
        }
        if !stack.is_empty() {
            return Err(ParseError("no element found: unclosed tags".into()));
        }
        root.ok_or_else(|| ParseError("no element found".into()))
    }

    /// Serialize like ElementTree `tostring(..., xml_declaration=True)` plus a newline.
    pub fn to_document(&self) -> Vec<u8> {
        let mut out = String::from("<?xml version='1.0' encoding='utf-8'?>\n");
        self.write(&mut out);
        out.push('\n');
        out.into_bytes()
    }

    pub fn to_string_fragment(&self) -> String {
        let mut out = String::new();
        self.write(&mut out);
        out
    }

    fn write(&self, out: &mut String) {
        out.push('<');
        out.push_str(&self.name);
        for (k, v) in &self.attrs {
            out.push(' ');
            out.push_str(k);
            out.push_str("=\"");
            out.push_str(&escape(v, true));
            out.push('"');
        }
        if self.children.is_empty() {
            out.push_str(" />");
            return;
        }
        out.push('>');
        for child in &self.children {
            match child {
                Node::Element(e) => e.write(out),
                Node::Text(t) => out.push_str(&escape(t, false)),
                Node::Comment(c) => {
                    out.push_str("<!--");
                    out.push_str(c);
                    out.push_str("-->");
                }
                Node::Raw(r) => out.push_str(r),
            }
        }
        out.push_str("</");
        out.push_str(&self.name);
        out.push('>');
    }
}

fn render_steps(steps: &[Step<'_>]) -> String {
    steps
        .iter()
        .map(|s| match s.attr {
            None => s.tag.to_owned(),
            Some((k, None)) => format!("{}[@{k}]", s.tag),
            Some((k, Some(v))) => format!("{}[@{k}='{v}']", s.tag),
        })
        .collect::<Vec<_>>()
        .join("/")
}

fn start_element(start: &BytesStart<'_>) -> Result<Element, quick_xml::Error> {
    let mut e = Element::new(&String::from_utf8_lossy(start.name().as_ref()));
    for attr in start.attributes() {
        let attr = attr.map_err(quick_xml::Error::from)?;
        let key = String::from_utf8_lossy(attr.key.as_ref()).into_owned();
        let value = attr.unescape_value()?.into_owned();
        e.attrs.push((key, value));
    }
    Ok(e)
}

fn escape(text: &str, attribute: bool) -> String {
    let mut out = String::with_capacity(text.len());
    for c in text.chars() {
        match c {
            '&' => out.push_str("&amp;"),
            '<' => out.push_str("&lt;"),
            '>' => out.push_str("&gt;"),
            '"' if attribute => out.push_str("&quot;"),
            '\n' if attribute => out.push_str("&#10;"),
            '\r' if attribute => out.push_str("&#13;"),
            '\t' if attribute => out.push_str("&#09;"),
            c => out.push(c),
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn roundtrip_and_paths() {
        let src = br#"<?xml version="1.0"?>
<labwc_config>
  <!-- keep me -->
  <theme><name>Intide</name><font place="ActiveWindow"><size>9</size></font></theme>
  <keyboard><keybind key="W-w"><action name="ToggleOverview"/></keybind></keyboard>
  <x a="1 &amp; 2">t &lt; u</x>
</labwc_config>"#;
        let mut root = Element::parse(src).unwrap();
        assert_eq!(root.find_text("theme/name").as_deref(), Some("Intide"));
        assert_eq!(root.find_text("theme/font[@place='ActiveWindow']/size").as_deref(), Some("9"));
        assert!(root.find("keyboard/keybind/action[@name='ToggleOverview']").is_some());
        assert!(root.find("theme/font[@place='Missing']").is_none());
        assert_eq!(root.find("x").unwrap().attr("a"), Some("1 & 2"));
        assert_eq!(root.find_text("x").as_deref(), Some("t < u"));
        root.find_mut("theme/name").unwrap().set_text("Other");
        let out = String::from_utf8(root.to_document()).unwrap();
        assert!(out.contains("<!-- keep me -->"));
        assert!(out.contains("<name>Other</name>"));
        assert!(out.contains("<action name=\"ToggleOverview\" />"));
        assert!(out.contains("a=\"1 &amp; 2\">t &lt; u</x>"));
        let again = Element::parse(out.as_bytes()).unwrap();
        assert_eq!(again, root);
    }

    #[test]
    fn errors() {
        assert!(Element::parse(b"<a><b></a>").is_err());
        assert!(Element::parse(b"").is_err());
        assert!(Element::parse(b"<a/><b/>").is_err());
    }
}

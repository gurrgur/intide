//! A tiny single-threaded signal: connect callbacks, emit to all of them.

use std::cell::{Cell, RefCell};
use std::rc::Rc;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct SignalHandlerId(u64);

pub struct Signal<A: ?Sized = ()> {
    handlers: RefCell<Vec<(u64, Rc<dyn Fn(&A)>)>>,
    next: Cell<u64>,
}

impl<A: ?Sized> Default for Signal<A> {
    fn default() -> Self {
        Signal { handlers: RefCell::new(Vec::new()), next: Cell::new(1) }
    }
}

impl<A: ?Sized> Signal<A> {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn connect<F: Fn(&A) + 'static>(&self, f: F) -> SignalHandlerId {
        let id = self.next.get();
        self.next.set(id + 1);
        self.handlers.borrow_mut().push((id, Rc::new(f)));
        SignalHandlerId(id)
    }

    pub fn disconnect(&self, id: SignalHandlerId) {
        self.handlers.borrow_mut().retain(|(i, _)| *i != id.0);
    }

    /// Call every handler; handlers may connect or disconnect while running.
    pub fn emit(&self, value: &A) {
        let handlers: Vec<Rc<dyn Fn(&A)>> = self.handlers.borrow().iter().map(|(_, h)| h.clone()).collect();
        for h in handlers {
            h(value);
        }
    }
}

impl Signal<()> {
    pub fn notify(&self) {
        self.emit(&());
    }
}

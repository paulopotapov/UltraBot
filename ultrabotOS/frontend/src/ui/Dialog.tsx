import { useEffect, useId, useRef, type ReactNode } from "react";
import { Button, ErrorNotice, useAction } from "./bits";

export function Dialog({ title, onClose, children, wide = false }: { title: ReactNode; onClose: () => void; children: ReactNode; wide?: boolean }) {
  const ref = useRef<HTMLDialogElement>(null);
  const id = useId();
  useEffect(() => {
    const opener = document.activeElement;
    const d = ref.current;
    if (d && !d.open) d.showModal();
    return () => {
      d?.close();
      if (opener instanceof HTMLElement) opener.focus();
    };
  }, []);
  return (
    <dialog
      ref={ref}
      className={wide ? "dialog dialog-wide" : "dialog"}
      aria-labelledby={id}
      onCancel={(e) => {
        e.preventDefault();
        onClose();
      }}
      // The browser closes a dialog on a second Escape without asking. If the page keeps it, for example during an
      // upload, it has to be shown again.
      onClose={() => {
        onClose();
        requestAnimationFrame(() => {
          if (ref.current && !ref.current.open) ref.current.showModal();
        });
      }}
    >
      <h2 id={id}>{title}</h2>
      {children}
    </dialog>
  );
}

interface ConfirmProps {
  title: ReactNode;
  children: ReactNode;
  action: string;
  busyLabel: string;
  danger?: boolean;
  onConfirm: () => Promise<unknown>;
  onClose: () => void;
}

/** Stays open while the request runs, and shows the server's refusal where the decision was made. */
export function ConfirmDialog({ title, children, action, busyLabel, danger = true, onConfirm, onClose }: ConfirmProps) {
  const act = useAction();
  return (
    <Dialog title={title} onClose={() => !act.busy && onClose()}>
      <div className="dialog-body">{children}</div>
      {act.error !== null && <ErrorNotice error={act.error} title="The server refused" />}
      <div className="dialog-actions">
        <Button onClick={onClose} disabled={act.busy}>
          Keep as is
        </Button>
        <Button
          kind={danger ? "danger" : "primary"}
          busy={act.busy}
          onClick={() => {
            void act.run(onConfirm).then((ok) => ok && onClose());
          }}
        >
          {act.busy ? busyLabel : action}
        </Button>
      </div>
    </Dialog>
  );
}

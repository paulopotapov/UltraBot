import { useId, useState, type ReactNode } from "react";

export interface Column<T> {
  key: string;
  header: string;
  cell: (row: T) => ReactNode;
  /** Makes the column sortable. Null sorts last in both directions. */
  sort?: (row: T) => string | number | null;
  numeric?: boolean;
  /** The cell that names the row. */
  primary?: boolean;
  /** Buttons and other content that needs no label on a phone. */
  bare?: boolean;
}

interface Props<T> {
  caption: string;
  columns: Column<T>[];
  rows: T[];
  rowKey: (row: T) => string;
  empty: ReactNode;
  initialSort?: [string, "asc" | "desc"];
  /** For many narrow number columns: headers may wrap. */
  dense?: boolean;
}

export function DataTable<T>({ caption, columns, rows, rowKey, empty, initialSort, dense = false }: Props<T>) {
  const [sort, setSort] = useState<[string, "asc" | "desc"] | undefined>(initialSort);
  const sortId = useId();
  const by = sort && columns.find((c) => c.key === sort[0])?.sort;
  const shown = by
    ? [...rows].sort((a, b) => {
        const x = by(a);
        const y = by(b);
        if (x === null || y === null) return x === y ? 0 : x === null ? 1 : -1;
        const d = typeof x === "number" && typeof y === "number" ? x - y : String(x).localeCompare(String(y), "en", { numeric: true });
        return sort[1] === "asc" ? d : -d;
      })
    : rows;
  const toggle = (key: string) => setSort(([k, d] = ["", "asc"]) => [key, k === key && d === "asc" ? "desc" : "asc"]);
  const sortable = columns.filter((c) => c.sort);

  if (rows.length === 0) return <div className="empty">{empty}</div>;
  return (
    <div className={dense ? "table-block table-dense" : "table-block"}>
      {sortable.length > 1 && (
        <div className="phone-sort">
          <label htmlFor={sortId}>Sort by</label>
          <select
            id={sortId}
            value={sort ? sort.join(" ") : ""}
            onChange={(e) => {
              const [k = "", d] = e.target.value.split(" ");
              setSort(k ? [k, d === "desc" ? "desc" : "asc"] : undefined);
            }}
          >
            {!initialSort && <option value="">Server order</option>}
            {sortable.flatMap((c) => [
              <option key={`${c.key} asc`} value={`${c.key} asc`}>
                {c.header}, ascending
              </option>,
              <option key={`${c.key} desc`} value={`${c.key} desc`}>
                {c.header}, descending
              </option>,
            ])}
          </select>
        </div>
      )}
      <div className="table-scroll" tabIndex={0} role="group" aria-label={caption}>
        <table role="table">
          <caption className="sr-only">{caption}</caption>
          <thead role="rowgroup">
            <tr role="row">
              {columns.map((c) => {
                const dir = sort?.[0] === c.key ? sort[1] : undefined;
                return (
                  <th
                    key={c.key}
                    role="columnheader"
                    scope="col"
                    className={c.numeric ? "numeric" : undefined}
                    aria-sort={c.sort ? (dir === "asc" ? "ascending" : dir === "desc" ? "descending" : "none") : undefined}
                  >
                    {c.sort ? (
                      <button type="button" className="sort" onClick={() => toggle(c.key)}>
                        {c.header}
                        <svg viewBox="0 0 8 10" aria-hidden="true" className={dir ? `sort-${dir}` : undefined}>
                          <path d="M4 0 7 4H1Z" />
                          <path d="M4 10 1 6h6Z" />
                        </svg>
                      </button>
                    ) : c.bare ? (
                      <span className="sr-only">{c.header}</span>
                    ) : (
                      c.header
                    )}
                  </th>
                );
              })}
            </tr>
          </thead>
          <tbody role="rowgroup">
            {shown.map((row) => (
              <tr role="row" key={rowKey(row)}>
                {columns.map((c) => {
                  const cls = [c.numeric && "numeric", c.primary && "primary", c.bare && "bare"].filter(Boolean).join(" ");
                  return c.primary ? (
                    <th key={c.key} role="rowheader" scope="row" className={cls}>
                      {c.cell(row)}
                    </th>
                  ) : (
                    <td key={c.key} role="cell" data-label={c.bare ? undefined : c.header} className={cls || undefined}>
                      {c.cell(row)}
                    </td>
                  );
                })}
              </tr>
            ))}
          </tbody>
        </table>
      </div>
    </div>
  );
}

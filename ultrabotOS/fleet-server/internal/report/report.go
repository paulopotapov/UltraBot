// Package report writes tables as CSV or JSON.
package report

import (
	"encoding/csv"
	"encoding/json"
	"fmt"
	"io"
	"strconv"
	"time"
)

type Table struct {
	Name    string
	Columns []string
	Rows    [][]any
	// Truncated means that older rows are missing.
	Truncated bool
}

// cell renders a value. Text that a spreadsheet would run as a formula is made inert with a leading apostrophe;
// numbers come from typed columns and stay numbers.
func cell(v any) string {
	switch x := v.(type) {
	case nil:
		return ""
	case int:
		return strconv.Itoa(x)
	case int64:
		return strconv.FormatInt(x, 10)
	case *int64:
		if x == nil {
			return ""
		}
		return strconv.FormatInt(*x, 10)
	case *float64:
		if x == nil {
			return ""
		}
		return strconv.FormatFloat(*x, 'f', 3, 64)
	case bool:
		return strconv.FormatBool(x)
	case time.Time:
		return x.UTC().Format(time.RFC3339Nano)
	case *time.Time:
		if x == nil {
			return ""
		}
		return x.UTC().Format(time.RFC3339Nano)
	}
	s := fmt.Sprint(v)
	if s != "" {
		switch s[0] {
		case '=', '+', '-', '@', '\t', '\r', '\n', '|', '%':
			return "'" + s
		}
	}
	return s
}

func (t *Table) CSV(w io.Writer) error {
	c := csv.NewWriter(w)
	if err := c.Write(t.Columns); err != nil {
		return err
	}
	for _, r := range t.Rows {
		out := make([]string, len(r))
		for i, v := range r {
			out[i] = cell(v)
		}
		if err := c.Write(out); err != nil {
			return err
		}
	}
	c.Flush()
	return c.Error()
}

func (t *Table) JSON(w io.Writer) error {
	items := make([]map[string]any, len(t.Rows))
	for i, r := range t.Rows {
		items[i] = map[string]any{}
		for j, v := range r {
			items[i][t.Columns[j]] = v
		}
	}
	enc := json.NewEncoder(w)
	enc.SetIndent("", " ")
	return enc.Encode(map[string]any{"report": t.Name, "generated_at": time.Now().UTC(), "truncated": t.Truncated, "items": items})
}

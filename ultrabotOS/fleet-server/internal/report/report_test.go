package report

import (
	"strings"
	"testing"
)

func TestCSVIsInert(t *testing.T) {
	n := int64(-5)
	tab := Table{Name: "x", Columns: []string{"a", "b"}, Rows: [][]any{{"=1+1", &n}, {"@SUM(A1)", nil}, {"-2", 3}, {"\tx", true}, {"a,\"b\"\nc", (*int64)(nil)}}}
	var b strings.Builder
	if err := tab.CSV(&b); err != nil {
		t.Fatal(err)
	}
	want := "a,b\n'=1+1,-5\n'@SUM(A1),\n'-2,3\n'\tx,true\n\"a,\"\"b\"\"\nc\",\n"
	if b.String() != want {
		t.Errorf("got %q, want %q", b.String(), want)
	}
}

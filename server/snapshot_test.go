package main

import (
	"net/url"
	"strings"
	"testing"
)

func TestAdminFilter(t *testing.T) {
	for _, query := range []string{"", "section=users", "section=connections&state=live", "section=connections&state=expired&page_size=100"} {
		values, _ := url.ParseQuery(query)
		if _, ok := parseAdminFilter(values); !ok {
			t.Errorf("unexpected rejection of %q", query)
		}
	}
	for _, query := range []string{"section=roles", "page=2", "section=users&page=0", "section=audit&page_size=101",
		"section=devices&state=live", "section=connections&state=unknown", "section=grants&page=x",
		"section=devices&q=%00", "section=users&q=" + strings.Repeat("x", 257)} {
		values, _ := url.ParseQuery(query)
		if _, ok := parseAdminFilter(values); ok {
			t.Errorf("unexpected acceptance of %q", query)
		}
	}
	values, _ := url.ParseQuery("section=devices&q=123+456+789&page=2&page_size=25")
	if f, ok := parseAdminFilter(values); !ok || f.page != 2 || f.size != 25 || f.query != "123456789" {
		t.Fatalf("unexpected filter: %+v", f)
	}
}

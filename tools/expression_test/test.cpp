#include <cstdlib>
#include <iostream>
#include <map>
#include <string>
#include "Expression.h"

int failures = 0;

void check(bool ok, const std::string& name) {
  std::cout << (ok ? "PASS " : "FAIL ") << name << "\n";
  if (!ok) failures++;
}

Value evaluate(const char* source, const std::map<std::string, Value>& values) {
  Expression expression;
  String error;
  if (!expression.compile(source, error)) {
    std::cout << "compile error for " << source << ": " << error.c_str() << "\n";
    return Value::unknown();
  }
  return expression.evaluate([&](const String& name, Value& out) {
    auto found = values.find(name.c_str());
    if (found == values.end()) return false;
    out = found->second;
    return true;
  });
}

void state(const char* source, const std::map<std::string, Value>& values,
           ValueType type, bool boolean = false) {
  Value value = evaluate(source, values);
  check(value.type == type && (type != ValueType::Bool || value.number == boolean), source);
}

void invalid(const char* source) {
  Expression expression;
  String error;
  check(!expression.compile(source, error) && error.length(), std::string("invalid: ") + source);
}

int main() {
  std::map<std::string, Value> v = {
    {"soc", Value::num(81)}, {"grid", Value::boolean(true)},
    {"mode", Value::string("Week")}, {"unknown", Value::unknown()},
    {"off", Value::boolean(false)},
  };
  state("soc > 80 && grid == true", v, ValueType::Bool, true);
  state("(soc < 80 || grid) && mode == \"Week\"", v, ValueType::Bool, true);
  state("!grid", v, ValueType::Bool, false);
  state("off && unknown", v, ValueType::Bool, false);
  state("grid || unknown", v, ValueType::Bool, true);
  state("unknown && grid", v, ValueType::Unknown);
  state("unknown || off", v, ValueType::Unknown);
  state("!unknown", v, ValueType::Unknown);
  state("missing == 1", v, ValueType::Unknown);
  state("soc >= 81 && soc <= 81 && soc != 80", v, ValueType::Bool, true);
  state("soc == 81", v, ValueType::Bool, true);
  state("soc < 100", v, ValueType::Bool, true);
  state("1 == 1", v, ValueType::Bool, true);
  state("12.5 > 9", v, ValueType::Bool, true);
  state("0.5 > 0.4", v, ValueType::Bool, true);
  state("-1 < -0.5", v, ValueType::Bool, true);
  state("mode != 'Day'", v, ValueType::Bool, true);
  state("mode > 1", v, ValueType::Unknown);
  state("soc > -1", v, ValueType::Bool, true);
  invalid(""); invalid("soc >"); invalid("soc & grid"); invalid("soc = 1");
  invalid("(soc > 1"); invalid("soc + 1"); invalid("mode == \"Week");
  Expression expression;
  String error;
  check(expression.compile("soc > 1 && soc < 100 && grid", error) &&
        expression.variables().size() == 2, "unique variables");
  int calls = 0;
  expression.compile("false && missing", error);
  Value result = expression.evaluate([&](const String&, Value& out) {
    calls++; out = Value::unknown(); return true;
  });
  check(result.type == ValueType::Bool && result.number == 0 && calls == 0,
        "AND short-circuit");
  return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}

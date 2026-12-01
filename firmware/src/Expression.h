#pragma once
// Small, safe expression language for automation rules. No arbitrary code.
// Supports names, numbers, strings, true/false, (), !, &&, ||, comparisons,
// arithmetic (+ - * / and unary minus) and abs(x), min(a, b), max(a, b).
// Any UNKNOWN operand makes arithmetic UNKNOWN; division by zero is UNKNOWN.
#include <Arduino.h>
#include <functional>
#include <vector>

enum class ValueType : uint8_t { Unknown, Number, Bool, String };

struct Value {
  ValueType type = ValueType::Unknown;
  double number = 0;
  String text;

  static Value unknown() { return {}; }
  static Value num(double v) { Value r; r.type = ValueType::Number; r.number = v; return r; }
  static Value boolean(bool v) { Value r; r.type = ValueType::Bool; r.number = v; return r; }
  static Value string(const String& v) { Value r; r.type = ValueType::String; r.text = v; return r; }
};

// false = unknown identifier; true + Unknown = known source without live data.
using ValueResolver = std::function<bool(const String& name, Value& out)>;

class Expression {
public:
  bool compile(const String& source, String& error);
  Value evaluate(const ValueResolver& resolver) const;
  std::vector<String> variables() const;
  const String& source() const { return _source; }

  // Public only so evaluation helpers can share the comparison operator type.
  enum class Op : uint8_t {
    Constant, Name, Not, And, Or, Eq, Ne, Lt, Le, Gt, Ge,
    Add, Sub, Mul, Div, Neg, Abs, Min, Max,
  };

private:
  struct Node {
    Op op = Op::Constant;
    int left = -1, right = -1;
    Value value;
    String name;
  };
  String _source;
  std::vector<Node> _nodes;
  int _root = -1;
  Value evalNode(int index, const ValueResolver& resolver) const;
  friend class ExpressionParser;
};

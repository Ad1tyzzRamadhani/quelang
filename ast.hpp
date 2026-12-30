#pragma once
#include <string>
#include <vector>
#include <memory>
#include <optional>

struct Expr;
struct Stmt;
struct Type;

// AST Base / Node Base

struct Node {
    virtual ~Node() = default;
    int line_start = -1, column_start = -1;
    int line_end = -1, column_end = -1;
    std::string file;
};

// Qualified Name System

struct QualifiedName : Node {
    std::vector<std::string> parts;
    bool is_absolute = false;
};

// Literal

struct Literal : Node {
    enum class Kind {
        Number, Float, Hex, Binary,
        Char, String, RawString,
        True, False, Null, None
    } kind;

    std::string value;
};

// Type System

enum class TypeQualifier { Const, Volatile, Mutable};

struct TypeModifier {
    enum class Kind { Pointer, Reference, FuncPtr } kind;
    std::vector<std::unique_ptr<Type>> func_params;
    std::unique_ptr<Type> func_return;
    std::unique_ptr<Type> throws_type;
};

struct Type : Node {
    bool is_array = false;
    bool unsized_array = false;
    std::vector<TypeQualifier> qualifiers;
    std::unique_ptr<QualifiedName> base;
    std::vector<TypeModifier> modifiers;
    std::unique_ptr<Literal> bit_width;
    std::vector<std::unique_ptr<Literal>> array_dims;
};

// Expr System

enum class BinaryOp {
    Add, Sub, Mul, Div, Mod,
    Eq, Ne, Lt, Lte, Gt, Gte,
    And, Or, Xor,
    BitAnd, BitOr, BitXor,
    Shl, Shr,
    Coalesce,
    In
};

enum class UnaryOp {
    Neg, Deref, Ref, Not, BitNot, Move
};

enum class AssignOp {
    Assign, AddEq, SubEq, MulEq, DivEq, ModEq
};

struct Expr : Node {
    enum class Kind {
        Literal, Ident,

        Unary,
        Binary,
        Assign,
        Ternary,
        Postfix,
        Try,
        Group, 

        Cast,
        New,
        Move,

        StructInit,
        ArrayLiteral, 
        Intrinsic, 
        Lambda, 
        Resume, 
    } kind;

    // BasicExpr
    std::unique_ptr<Literal> literal;
    std::unique_ptr<QualifiedName> ident;

    // Tambahkan pada enum Expr::Kind:
    // Lambda

    struct LambdaCapture {
        std::string name;
        bool by_ref = false; // true jika &x (capture alamat/referensi), false jika salinan nilai
    };

    struct LambdaExpr {
        struct Param {
            std::unique_ptr<Type> type;
            std::string name;
            std::unique_ptr<Expr> init;
        };
        std::vector<LambdaCapture> captures; // kosong jika tanpa capture
        std::vector<Param> params;
        std::unique_ptr<Type> return_type;
        std::unique_ptr<Type> throws_type;
        bool is_throws = false;
        std::unique_ptr<Stmt> body;
    };

    LambdaExpr lambda;

    // UnaryOp
    struct {
        UnaryOp op;
        std::unique_ptr<Expr> expr;
    } unary;

    struct {
        std::unique_ptr<Expr> expr;
    } try_expr;

    struct {
        std::unique_ptr<Expr> expr;
    } resume_expr;
    // BinaryOp
    struct {
        BinaryOp op;
        std::unique_ptr<Expr> lhs;
        std::unique_ptr<Expr> rhs;
    } binary;

    struct {
        std::unique_ptr<Expr> expr;
    } group;

    // Single Assign Expr -> a = add(5,7);
    struct {
        AssignOp op;
        std::unique_ptr<Expr> lhs;
        std::unique_ptr<Expr> rhs;
    } assign;

    // Ternary
    struct {
        std::unique_ptr<Expr> cond;
        std::unique_ptr<Expr> then_expr;
        std::unique_ptr<Expr> else_expr;
    } ternary;

    struct {
        std::string name;
        std::unique_ptr<Type> type;
        std::vector<std::unique_ptr<Expr>> args;
    } intrinsic;

    // PostFix Op
    struct PostfixOp {
        enum class Kind { MemberAccess, SafeArrow, Arrow, Call, Index } kind;

        std::string name;
        std::vector<std::unique_ptr<Expr>> args;
        std::unique_ptr<Expr> index;
    };

    struct {
        std::unique_ptr<Expr> base;
        std::vector<PostfixOp> ops;
    } postfix;

    // cast -> foo as! T;
    struct {
        std::unique_ptr<Expr> base;
        std::unique_ptr<Type> target;
    } cast;

    // new
    struct {
        std::unique_ptr<QualifiedName> type;
        std::vector<std::unique_ptr<Expr>> args;
        std::vector<std::unique_ptr<Expr>> array_dims;
        std::unique_ptr<Literal> alloc_size;
    } new_expr;

    struct {
        std::unique_ptr<Type> type_name;
        std::vector<std::pair<std::optional<std::string>, std::unique_ptr<Expr>>> fields;
    } struct_init;

    std::vector<std::unique_ptr<Expr>> array_items;
    std::vector<int> array_size;
};

// Statement

struct UseDecl;
struct Constructor;
enum class Visibility { Private, Public };

struct VarDecl : Node {
    Visibility visibility = Visibility::Private;
    std::unique_ptr<Type> type;
    struct Item {
        std::string name;
        std::unique_ptr<Expr> init;
        std::vector<std::unique_ptr<Expr>> args;
        std::unique_ptr<Literal> bit_width;
        bool is_array = false;
    };

    std::vector<Item> items;
    bool is_atomic = false;
    bool is_static = false;
    bool is_extern = false;
    bool is_none = false;
};

struct Stmt : Node {
    enum class Kind {
        VarDecl, If, While, DoStmt,
        Return, Break, Continue, SwitchCase,
        ExprStmt, Block, ThrowStmt,
        Label, Jump, Unsafe, Yield, 
        Drop, Wipe, ArrayStream, ForIn
    } kind;

    struct {
        std::vector<std::unique_ptr<Stmt>> stmts;
    } block;

    VarDecl var_decl;

    struct IfStmt {
        std::unique_ptr<Expr> cond;
        std::unique_ptr<Stmt> then_block;

        struct Elif {
            std::unique_ptr<Expr> cond;
            std::unique_ptr<Stmt> block;
        };

        std::vector<Elif> elifs;
        std::unique_ptr<Stmt> else_block;
    } if_stmt;

    struct ForInStmt {
        std::string var_name;                     
        std::unique_ptr<Type> var_type;           
        std::unique_ptr<Expr> iterable;           
        std::unique_ptr<Expr> where_cond;         
        std::unique_ptr<Stmt> body;               
    } for_in_stmt;

    struct {
        std::unique_ptr<Expr> cond;
        std::unique_ptr<Stmt> body;
    } while_stmt;

    struct {
        std::unique_ptr<Expr> target;                   // Contoh: out_ (sisi kiri panah pertama)
        std::vector<std::unique_ptr<Expr>> sources;     // Contoh: [src1, src2, "literal"] (rantai sisi kanan)
    } array_stream;

    struct {
        std::unique_ptr<Stmt> body;
        std::unique_ptr<Expr> cond;

        bool iscatch = false;
        VarDecl error_var;
        std::unique_ptr<Stmt> catch_body;
    } do_stmt;

    struct SwitchStmt {
        std::unique_ptr<Expr> expr;

        struct Case {
            bool is_default = false;
            std::vector<std::unique_ptr<Expr>> values;
            std::unique_ptr<Stmt> body;
        };

        std::vector<Case> cases;
    } switch_stmt;

    std::unique_ptr<Expr> expr_stmt;

    struct {
        std::unique_ptr<Expr> expr;
        std::unique_ptr<Expr> array_size;
    } drop_stmt;

    struct {
        std::unique_ptr<Expr> expr;
        bool is_array = false;
    } wipe_stmt;

    struct {
        std::unique_ptr<Expr> expr;
    } throw_stmt;

    struct {
        std::unique_ptr<Stmt> stmt;
    } unsafe_stmt;

    std::string label;
    std::string jump_target;

    std::unique_ptr<Expr> return_values;
};

// Top Level Scope Program

struct ForwardDecl : Node {
    Visibility visibility = Visibility::Private;
    enum class Kind { Struct, Function } kind;
    std::unique_ptr<QualifiedName> name;
    std::unique_ptr<Type> return_types;
    std::vector<std::unique_ptr<Type>> params;
    std::unique_ptr<Type> throws_type;
    bool is_static = false;
    bool is_extern = false;
    bool is_const = false; // void foo() const;
    bool is_noreturn = false;
    bool is_throws = false;
};

struct WrapDecl {
    std::unique_ptr<Type> param_type;
    std::string param_name;
};

struct WrapBinding : Node {
    std::unique_ptr<QualifiedName> target;
    std::vector<std::string> params;
    std::unique_ptr<Expr> wrapper;
};

struct Annotation : Node {
    std::unique_ptr<Expr> expression;
};

struct Function : Node {
    Visibility visibility = Visibility::Private;

    std::unique_ptr<Type> return_types;
    std::unique_ptr<QualifiedName> name;

    struct Param {
        std::unique_ptr<Type> type;
        std::string name;
        std::unique_ptr<Expr> init;
    };
    std::vector<Param> params;
    std::optional<WrapDecl> wrap;
    std::unique_ptr<Annotation> annotation;

    std::unique_ptr<Stmt> body;
    std::unique_ptr<Type> throws_type;

    bool is_static = false; // static void foo();
    bool is_const = false; // void foo() const;
    bool is_noreturn = false;
    bool is_coroutine = false;
    bool is_throws = false;
};

// Data Structure

struct UnionDef : Node {
    Visibility visibility = Visibility::Private;
    std::unique_ptr<QualifiedName> name;

    struct Field {
        std::unique_ptr<Type> type;
        std::string name;
    };

    std::vector<Field> fields;
    std::optional<std::string> default_field;
};

struct Constructor : Node {
    struct Param {
        std::unique_ptr<Type> type;
        std::string name;
        std::unique_ptr<Expr> init;
    };
    std::vector<Param> params;
    std::unique_ptr<Stmt> body;
};

struct Destructor : Node {
    std::unique_ptr<Stmt> body;
};

// Deklarasi Method di dalam Interface (belum ada body)
struct InterfaceMethod : Node {
    std::unique_ptr<Type> return_types;
    std::string name;

    struct Param {
        std::unique_ptr<Type> type;
        std::string name;
        std::unique_ptr<Expr> init;
    };
    std::vector<Param> params;

    std::unique_ptr<Type> throws_type;
    bool is_const = false;
    bool is_noreturn = false;
    bool is_throws = false;
};

// Definisi Interface (field untuk static composition, method untuk dynamic dispatch)
struct InterfaceDef : Node {
    Visibility visibility = Visibility::Private;
    std::unique_ptr<QualifiedName> name;

    // Field statis yang akan di-compose ke layout struct turunan
    std::vector<UnionDef::Field> fields;

    // Method dinamis yang masuk ke vtable / fat pointer
    std::vector<InterfaceMethod> methods;
};


struct StructDef : Node {
    Visibility visibility = Visibility::Private;
    std::unique_ptr<QualifiedName> name;
    std::vector<std::unique_ptr<Node>> members;
    std::unique_ptr<QualifiedName> base;
    std::unique_ptr<Constructor> ctor;
    std::unique_ptr<Destructor> dtor;
    std::unique_ptr<Constructor> default_ctor;
    std::optional<std::string> default_field;
};

// Enum ( Enum Union & Constant Enum )

struct EnumDef : Node {
    Visibility visibility = Visibility::Private;
    std::unique_ptr<QualifiedName> name;
    std::unique_ptr<Type> underlying_type;

    struct Item {
        std::string name;
        std::unique_ptr<Expr> value;
    };

    std::vector<Item> items;
};

struct NamespaceDecl : Node {
    std::unique_ptr<QualifiedName> name;
    std::vector<std::unique_ptr<Node>> items;
};

struct FileProgram : Node {
    std::vector<std::unique_ptr<Node>> decls;
};

#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Pastikan `ast.hpp` di-#include sebelum file ini (misal di main.cpp atau via -include ast.hpp)
// #include "../ast.hpp"

namespace coro_lower {

struct YieldSite {
    int state_id = 0;
    Stmt* yield_stmt = nullptr;
};

struct ParamSlot {
    std::string name;
    const Type* type = nullptr; // tidak meng-copy Type*
};

struct LocalSlot {
    std::string name;
    const Type* type = nullptr;
    bool is_array = false;
};

struct CoroInfo {
    std::string orig_name;
    std::string frame_type_name;   // T (misal: saringGenap__CoroFrame)
    std::string init_fn_name;      // saringGenap__init
    std::string resume_fn_name;    // saringGenap__resume -> bool
    std::vector<ParamSlot> params;
    std::vector<LocalSlot> locals;
    std::vector<YieldSite> yields;
    const Type* ret_type = nullptr;
};

class CoroLowerer {
public:
    void run(FileProgram* program) {
        if (!program) return;

        // 1. Kumpulkan semua fungsi coroutine (is_coroutine == true) dan ganti dengan struct + __init + __resume
        std::vector<std::unique_ptr<Node>> next_decls;
        next_decls.reserve(program->decls.size() * 3);

        for (auto& decl : program->decls) {
            if (auto* fn = dynamic_cast<Function*>(decl.get())) {
                if (fn->is_coroutine) {
                    CoroInfo info = analyze_coroutine(fn);
                    std::string key = info.orig_name;
                    coros_[key] = info;
                    frame_to_coro_[info.frame_type_name] = key;

                    generate_frame_struct_to(next_decls, coros_[key]);
                    generate_init_and_resume_to(next_decls, coros_[key], fn);
                    continue; // fungsi coroutine asli digantikan oleh __init dan __resume
                }
            } else if (auto* ns = dynamic_cast<NamespaceDecl*>(decl.get())) {
                run_in_items(ns->items);
            }
            next_decls.push_back(std::move(decl));
        }

        program->decls = std::move(next_decls);

        // 2. Rewrite ekspresi `resume expr` dan pemanggilan coroutine di seluruh program
        for (auto& decl : program->decls) {
            rewrite_node(decl.get());
        }
    }

private:
    std::unordered_map<std::string, CoroInfo> coros_;
    std::unordered_map<std::string, std::string> frame_to_coro_;
    std::unordered_map<std::string, std::string> var_to_frame_type_;

    void run_in_items(std::vector<std::unique_ptr<Node>>& items) {
        std::vector<std::unique_ptr<Node>> next_items;
        next_items.reserve(items.size() * 3);

        for (auto& item : items) {
            if (auto* fn = dynamic_cast<Function*>(item.get())) {
                if (fn->is_coroutine) {
                    CoroInfo info = analyze_coroutine(fn);
                    std::string key = info.orig_name;
                    coros_[key] = info;
                    frame_to_coro_[info.frame_type_name] = key;

                    generate_frame_struct_to(next_items, coros_[key]);
                    generate_init_and_resume_to(next_items, coros_[key], fn);
                    continue;
                }
            }
            next_items.push_back(std::move(item));
        }

        items = std::move(next_items);
        for (auto& item : items) {
            rewrite_node(item.get());
        }
    }

    static std::string qname_to_flat(const QualifiedName* qn) {
        if (!qn || qn->parts.empty()) return "anon_coro";
        std::string out;
        for (size_t i = 0; i < qn->parts.size(); ++i) {
            if (i > 0) out += "_";
            out += qn->parts[i];
        }
        return out;
    }

    static std::unique_ptr<Type> make_int_type() {
        auto t = std::make_unique<Type>();
        t->base = std::make_unique<QualifiedName>();
        t->base->parts = {"int"};
        return t;
    }

    static std::unique_ptr<Type> make_bool_type() {
        auto t = std::make_unique<Type>();
        t->base = std::make_unique<QualifiedName>();
        t->base->parts = {"bool"};
        return t;
    }

    static std::unique_ptr<Type> make_ptr_type(const std::string& base_name) {
        auto t = std::make_unique<Type>();
        t->base = std::make_unique<QualifiedName>();
        t->base->parts = {base_name};
        TypeModifier mod;
        mod.kind = TypeModifier::Kind::Pointer;
        t->modifiers.push_back(std::move(mod));
        return t;
    }

    static std::unique_ptr<Expr> make_ident_expr(const std::string& name) {
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Ident;
        e->ident = std::make_unique<QualifiedName>();
        e->ident->parts = {name};
        return e;
    }

    static std::unique_ptr<Expr> make_int_lit(int v) {
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Literal;
        e->literal = std::make_unique<Literal>();
        e->literal->kind = Literal::Kind::Number;
        e->literal->value = std::to_string(v);
        return e;
    }

    static std::unique_ptr<Expr> make_bool_lit(bool b) {
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Literal;
        e->literal = std::make_unique<Literal>();
        e->literal->kind = b ? Literal::Kind::True : Literal::Kind::False;
        e->literal->value = b ? "true" : "false";
        return e;
    }

    static std::unique_ptr<Expr> make_arrow_field(const std::string& obj_name, const std::string& field_name) {
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Kind::Postfix;
        e->postfix.base = make_ident_expr(obj_name);

        Expr::PostfixOp op;
        op.kind = Expr::PostfixOp::Kind::Arrow;
        op.name = field_name;
        e->postfix.ops.push_back(std::move(op));
        return e;
    }

    static std::unique_ptr<Stmt> make_field_assign_stmt(
        const std::string& obj_name,
        const std::string& field_name,
        std::unique_ptr<Expr> rhs
    ) {
        auto assign = std::make_unique<Expr>();
        assign->kind = Expr::Kind::Assign;
        assign->assign.op = AssignOp::Assign;
        assign->assign.lhs = make_arrow_field(obj_name, field_name);
        assign->assign.rhs = std::move(rhs);

        auto st = std::make_unique<Stmt>();
        st->kind = Stmt::Kind::ExprStmt;
        st->expr_stmt = std::move(assign);
        return st;
    }

    static std::unique_ptr<Stmt> make_return_stmt(std::unique_ptr<Expr> val) {
        auto st = std::make_unique<Stmt>();
        st->kind = Stmt::Kind::Return;
        st->return_values = std::move(val);
        return st;
    }

    static std::unique_ptr<Stmt> make_label_stmt(const std::string& lbl) {
        auto st = std::make_unique<Stmt>();
        st->kind = Stmt::Kind::Label;
        st->label = lbl;
        return st;
    }

    static std::unique_ptr<Stmt> make_jump_stmt(const std::string& target) {
        auto st = std::make_unique<Stmt>();
        st->kind = Stmt::Kind::Jump;
        st->jump_target = target;
        return st;
    }

    static std::unique_ptr<Literal> clone_literal(const Literal* lit) {
        if (!lit) return nullptr;
        auto out = std::make_unique<Literal>();
        out->kind = lit->kind;
        out->value = lit->value;
        out->line_start = lit->line_start;
        out->column_start = lit->column_start;
        out->line_end = lit->line_end;
        out->column_end = lit->column_end;
        out->file = lit->file;
        return out;
    }

    static TypeModifier clone_modifier(const TypeModifier& mod) {
        TypeModifier out;
        out.kind = mod.kind;
        for (const auto& fp : mod.func_params) {
            out.func_params.push_back(clone_type(fp.get()));
        }
        if (mod.func_return) {
            out.func_return = clone_type(mod.func_return.get());
        }
        if (mod.throws_type) {
            out.throws_type = clone_type(mod.throws_type.get());
        }
        return out;
    }

    static std::unique_ptr<Type> clone_type(const Type* t) {
        if (!t) return nullptr;
        auto out = std::make_unique<Type>();
        out->is_array = t->is_array;
        out->unsized_array = t->unsized_array;
        out->qualifiers = t->qualifiers;
        out->line_start = t->line_start;
        out->column_start = t->column_start;
        out->line_end = t->line_end;
        out->column_end = t->column_end;
        out->file = t->file;

        if (t->base) {
            out->base = std::make_unique<QualifiedName>();
            out->base->parts = t->base->parts;
            out->base->is_absolute = t->base->is_absolute;
        }
        for (const auto& m : t->modifiers) {
            out->modifiers.push_back(clone_modifier(m));
        }
        if (t->bit_width) {
            out->bit_width = clone_literal(t->bit_width.get());
        }
        for (const auto& dim : t->array_dims) {
            out->array_dims.push_back(clone_literal(dim.get()));
        }
        return out;
    }

    static std::unique_ptr<Expr> clone_expr(const Expr* e, const std::unordered_set<std::string>& frame_vars) {
        if (!e) return nullptr;

        if (e->kind == Expr::Kind::Ident && e->ident && !e->ident->is_absolute && !e->ident->parts.empty()) {
            const std::string& name = e->ident->parts.back();
            if (name != "__coro" && frame_vars.count(name)) {
                return make_arrow_field("__coro", name);
            }
        }

        auto out = std::make_unique<Expr>();
        out->kind = e->kind;
        out->line_start = e->line_start;
        out->column_start = e->column_start;
        out->line_end = e->line_end;
        out->column_end = e->column_end;
        out->file = e->file;

        switch (e->kind) {
            case Expr::Kind::Literal:
                out->literal = clone_literal(e->literal.get());
                break;
            case Expr::Kind::Ident:
                if (e->ident) {
                    out->ident = std::make_unique<QualifiedName>();
                    out->ident->parts = e->ident->parts;
                    out->ident->is_absolute = e->ident->is_absolute;
                }
                break;
            case Expr::Kind::Group:
                out->group.expr = clone_expr(e->group.expr.get(), frame_vars);
                break;
            case Expr::Kind::Unary:
                out->unary.op = e->unary.op;
                out->unary.expr = clone_expr(e->unary.expr.get(), frame_vars);
                break;
            case Expr::Kind::Resume:
                out->resume_expr.expr = clone_expr(e->resume_expr.expr.get(), frame_vars);
                break;
            case Expr::Kind::Binary:
                out->binary.op = e->binary.op;
                out->binary.lhs = clone_expr(e->binary.lhs.get(), frame_vars);
                out->binary.rhs = clone_expr(e->binary.rhs.get(), frame_vars);
                break;
            case Expr::Kind::Assign:
                out->assign.op = e->assign.op;
                out->assign.lhs = clone_expr(e->assign.lhs.get(), frame_vars);
                out->assign.rhs = clone_expr(e->assign.rhs.get(), frame_vars);
                break;
            case Expr::Kind::Ternary:
                out->ternary.cond = clone_expr(e->ternary.cond.get(), frame_vars);
                out->ternary.then_expr = clone_expr(e->ternary.then_expr.get(), frame_vars);
                out->ternary.else_expr = clone_expr(e->ternary.else_expr.get(), frame_vars);
                break;
            case Expr::Kind::Cast:
                out->cast.base = clone_expr(e->cast.base.get(), frame_vars);
                out->cast.target = clone_type(e->cast.target.get());
                break;
            case Expr::Kind::Postfix:
                out->postfix.base = clone_expr(e->postfix.base.get(), frame_vars);
                for (const auto& op : e->postfix.ops) {
                    Expr::PostfixOp cop;
                    cop.kind = op.kind;
                    cop.name = op.name;
                    cop.index = clone_expr(op.index.get(), frame_vars);
                    for (const auto& a : op.args) {
                        cop.args.push_back(clone_expr(a.get(), frame_vars));
                    }
                    out->postfix.ops.push_back(std::move(cop));
                }
                break;
            case Expr::Kind::Intrinsic:
                out->intrinsic.name = e->intrinsic.name;
                out->intrinsic.type = clone_type(e->intrinsic.type.get());
                for (const auto& a : e->intrinsic.args) {
                    out->intrinsic.args.push_back(clone_expr(a.get(), frame_vars));
                }
                break;
            default:
                break;
        }
        return out;
    }

    std::unique_ptr<Stmt> clone_and_lower_stmt(const Stmt* st, const std::unordered_set<std::string>& frame_vars, int& next_yield_id) {
        if (!st) return nullptr;

        if (st->kind == Stmt::Kind::Yield) {
            int sid = next_yield_id++;
            std::string after_label = "__coro_resume_after_" + std::to_string(sid);

            auto blk = std::make_unique<Stmt>();
            blk->kind = Stmt::Kind::Block;
            blk->block.stmts.push_back(make_field_assign_stmt("__coro", "__state", make_int_lit(sid)));
            blk->block.stmts.push_back(make_return_stmt(make_bool_lit(true)));
            blk->block.stmts.push_back(make_label_stmt(after_label));
            return blk;
        }

        auto out = std::make_unique<Stmt>();
        out->kind = st->kind;
        out->label = st->label;
        out->jump_target = st->jump_target;
        out->line_start = st->line_start;
        out->column_start = st->column_start;
        out->line_end = st->line_end;
        out->column_end = st->column_end;
        out->file = st->file;

        switch (st->kind) {
            case Stmt::Kind::Block: {
                for (const auto& child : st->block.stmts) {
                    if (child) {
                        out->block.stmts.push_back(clone_and_lower_stmt(child.get(), frame_vars, next_yield_id));
                    }
                }
                break;
            }
            case Stmt::Kind::VarDecl: {
                auto lowered_blk = std::make_unique<Stmt>();
                lowered_blk->kind = Stmt::Kind::Block;

                for (const auto& item : st->var_decl.items) {
                    if (frame_vars.count(item.name)) {
                        if (item.init) {
                            lowered_blk->block.stmts.push_back(
                                make_field_assign_stmt("__coro", item.name, clone_expr(item.init.get(), frame_vars))
                            );
                        }
                        continue;
                    }

                    auto single_decl = std::make_unique<Stmt>();
                    single_decl->kind = Stmt::Kind::VarDecl;
                    single_decl->var_decl.visibility = st->var_decl.visibility;
                    single_decl->var_decl.type = clone_type(st->var_decl.type.get());
                    single_decl->var_decl.is_atomic = st->var_decl.is_atomic;
                    single_decl->var_decl.is_static = st->var_decl.is_static;
                    single_decl->var_decl.is_extern = st->var_decl.is_extern;
                    single_decl->var_decl.is_none = st->var_decl.is_none;

                    VarDecl::Item citem;
                    citem.name = item.name;
                    citem.init = clone_expr(item.init.get(), frame_vars);
                    citem.bit_width = clone_literal(item.bit_width.get());
                    citem.is_array = item.is_array;
                    for (const auto& a : item.args) {
                        citem.args.push_back(clone_expr(a.get(), frame_vars));
                    }
                    single_decl->var_decl.items.push_back(std::move(citem));
                    lowered_blk->block.stmts.push_back(std::move(single_decl));
                }

                return lowered_blk;
            }
            case Stmt::Kind::ExprStmt: {
                out->expr_stmt = clone_expr(st->expr_stmt.get(), frame_vars);
                break;
            }
            case Stmt::Kind::Return: {
                out->return_values = clone_expr(st->return_values.get(), frame_vars);
                break;
            }
            case Stmt::Kind::If: {
                out->if_stmt.cond = clone_expr(st->if_stmt.cond.get(), frame_vars);
                out->if_stmt.then_block = clone_and_lower_stmt(st->if_stmt.then_block.get(), frame_vars, next_yield_id);
                for (const auto& el : st->if_stmt.elifs) {
                    Stmt::IfStmt::Elif cel;
                    cel.cond = clone_expr(el.cond.get(), frame_vars);
                    cel.block = clone_and_lower_stmt(el.block.get(), frame_vars, next_yield_id);
                    out->if_stmt.elifs.push_back(std::move(cel));
                }
                out->if_stmt.else_block = clone_and_lower_stmt(st->if_stmt.else_block.get(), frame_vars, next_yield_id);
                break;
            }
            case Stmt::Kind::While: {
                out->while_stmt.cond = clone_expr(st->while_stmt.cond.get(), frame_vars);
                out->while_stmt.body = clone_and_lower_stmt(st->while_stmt.body.get(), frame_vars, next_yield_id);
                break;
            }
            case Stmt::Kind::DoStmt: {
                out->do_stmt.body = clone_and_lower_stmt(st->do_stmt.body.get(), frame_vars, next_yield_id);
                out->do_stmt.cond = clone_expr(st->do_stmt.cond.get(), frame_vars);
                out->do_stmt.iscatch = st->do_stmt.iscatch;
                out->do_stmt.catch_body = clone_and_lower_stmt(st->do_stmt.catch_body.get(), frame_vars, next_yield_id);
                break;
            }
            case Stmt::Kind::ForIn: {
                out->for_in_stmt.var_name = st->for_in_stmt.var_name;
                out->for_in_stmt.var_type = clone_type(st->for_in_stmt.var_type.get());
                out->for_in_stmt.iterable = clone_expr(st->for_in_stmt.iterable.get(), frame_vars);
                out->for_in_stmt.where_cond = clone_expr(st->for_in_stmt.where_cond.get(), frame_vars);
                out->for_in_stmt.body = clone_and_lower_stmt(st->for_in_stmt.body.get(), frame_vars, next_yield_id);
                break;
            }
            case Stmt::Kind::SwitchCase: {
                out->switch_stmt.expr = clone_expr(st->switch_stmt.expr.get(), frame_vars);
                for (const auto& c : st->switch_stmt.cases) {
                    Stmt::SwitchStmt::Case cc;
                    cc.is_default = c.is_default;
                    for (const auto& v : c.values) {
                        cc.values.push_back(clone_expr(v.get(), frame_vars));
                    }
                    cc.body = clone_and_lower_stmt(c.body.get(), frame_vars, next_yield_id);
                    out->switch_stmt.cases.push_back(std::move(cc));
                }
                break;
            }
            case Stmt::Kind::Unsafe: {
                out->unsafe_stmt.stmt = clone_and_lower_stmt(st->unsafe_stmt.stmt.get(), frame_vars, next_yield_id);
                break;
            }
            default:
                break;
        }
        return out;
    }

    CoroInfo analyze_coroutine(Function* fn) {
        CoroInfo info;
        info.orig_name = qname_to_flat(fn->name.get());
        info.frame_type_name = info.orig_name + "__CoroFrame";
        info.init_fn_name = info.orig_name + "__init";
        info.resume_fn_name = info.orig_name + "__resume";
        info.ret_type = fn->return_types.get();

        for (const auto& p : fn->params) {
            info.params.push_back(ParamSlot{p.name, p.type.get()});
        }

        int next_state = 1; // 0 = awal, 1..N = titik yield;, -1 = selesai
        collect_locals_and_yields(fn->body.get(), info, next_state);
        return info;
    }

    void collect_locals_and_yields(Stmt* stmt, CoroInfo& info, int& next_state) {
        if (!stmt) return;

        switch (stmt->kind) {
            case Stmt::Kind::VarDecl: {
                const Type* decl_t = stmt->var_decl.type.get();
                for (const auto& item : stmt->var_decl.items) {
                    info.locals.push_back(LocalSlot{item.name, decl_t, item.is_array});
                }
                break;
            }
            case Stmt::Kind::Yield: {
                info.yields.push_back(YieldSite{next_state++, stmt});
                break;
            }
            case Stmt::Kind::Block: {
                for (auto& s : stmt->block.stmts) {
                    collect_locals_and_yields(s.get(), info, next_state);
                }
                break;
            }
            case Stmt::Kind::If: {
                collect_locals_and_yields(stmt->if_stmt.then_block.get(), info, next_state);
                for (auto& el : stmt->if_stmt.elifs) {
                    collect_locals_and_yields(el.block.get(), info, next_state);
                }
                collect_locals_and_yields(stmt->if_stmt.else_block.get(), info, next_state);
                break;
            }
            case Stmt::Kind::While: {
                collect_locals_and_yields(stmt->while_stmt.body.get(), info, next_state);
                break;
            }
            case Stmt::Kind::DoStmt: {
                collect_locals_and_yields(stmt->do_stmt.body.get(), info, next_state);
                collect_locals_and_yields(stmt->do_stmt.catch_body.get(), info, next_state);
                break;
            }
            case Stmt::Kind::ForIn: {
                info.locals.push_back(LocalSlot{
                    stmt->for_in_stmt.var_name,
                    stmt->for_in_stmt.var_type.get(),
                    false
                });
                collect_locals_and_yields(stmt->for_in_stmt.body.get(), info, next_state);
                break;
            }
            case Stmt::Kind::SwitchCase: {
                for (auto& c : stmt->switch_stmt.cases) {
                    collect_locals_and_yields(c.body.get(), info, next_state);
                }
                break;
            }
            case Stmt::Kind::Unsafe: {
                collect_locals_and_yields(stmt->unsafe_stmt.stmt.get(), info, next_state);
                break;
            }
            default:
                break;
        }
    }

    void generate_frame_struct_to(std::vector<std::unique_ptr<Node>>& out_decls, const CoroInfo& info) {
        auto sdef = std::make_unique<StructDef>();
        sdef->name = std::make_unique<QualifiedName>();
        sdef->name->parts = {info.frame_type_name};

        // Field wajib: int __state; (0 = init, 1..N = yield point, -1 = done)
        auto state_field = std::make_unique<VarDecl>();
        state_field->type = make_int_type();
        VarDecl::Item st_item;
        st_item.name = "__state";
        state_field->items.push_back(std::move(st_item));
        sdef->members.push_back(std::move(state_field));

        // Simpan parameter fungsi ke frame
        for (const auto& p : info.params) {
            auto p_decl = std::make_unique<VarDecl>();
            p_decl->type = p.type ? clone_type(p.type) : make_int_type();
            VarDecl::Item p_item;
            p_item.name = p.name;
            p_decl->items.push_back(std::move(p_item));
            sdef->members.push_back(std::move(p_decl));
        }

        // Simpan variabel lokal ke frame
        for (const auto& loc : info.locals) {
            auto l_decl = std::make_unique<VarDecl>();
            l_decl->type = loc.type ? clone_type(loc.type) : make_int_type();
            VarDecl::Item l_item;
            l_item.name = loc.name;
            l_item.is_array = loc.is_array;
            l_decl->items.push_back(std::move(l_item));
            sdef->members.push_back(std::move(l_decl));
        }

        out_decls.push_back(std::move(sdef));
    }

    void generate_init_and_resume_to(std::vector<std::unique_ptr<Node>>& out_decls, const CoroInfo& info, Function* orig_fn) {
        // 1. Fungsi <name>__init(params...) -> <frame_type_name>*
        auto init_fn = std::make_unique<Function>();
        init_fn->name = std::make_unique<QualifiedName>();
        init_fn->name->parts = {info.init_fn_name};
        init_fn->is_coroutine = false;
        init_fn->return_types = make_ptr_type(info.frame_type_name);

        for (const auto& p : info.params) {
            Function::Param cp;
            cp.name = p.name;
            cp.type = p.type ? clone_type(p.type) : make_int_type();
            init_fn->params.push_back(std::move(cp));
        }

        auto init_body = std::make_unique<Stmt>();
        init_body->kind = Stmt::Kind::Block;

        // __frame = __qalloc(256)
        auto alloc_call = std::make_unique<Expr>();
        alloc_call->kind = Expr::Kind::Postfix;
        alloc_call->postfix.base = make_ident_expr("__qalloc");
        Expr::PostfixOp alloc_op;
        alloc_op.kind = Expr::PostfixOp::Kind::Call;
        alloc_op.args.push_back(make_int_lit(256));
        alloc_call->postfix.ops.push_back(std::move(alloc_op));

        auto frame_decl = std::make_unique<Stmt>();
        frame_decl->kind = Stmt::Kind::VarDecl;
        frame_decl->var_decl.type = make_ptr_type(info.frame_type_name);
        VarDecl::Item f_item;
        f_item.name = "__frame";
        f_item.init = std::move(alloc_call);
        frame_decl->var_decl.items.push_back(std::move(f_item));
        init_body->block.stmts.push_back(std::move(frame_decl));

        // __frame->__state = 0
        init_body->block.stmts.push_back(make_field_assign_stmt("__frame", "__state", make_int_lit(0)));

        // Salin parameter ke __frame->param
        for (const auto& p : info.params) {
            init_body->block.stmts.push_back(make_field_assign_stmt("__frame", p.name, make_ident_expr(p.name)));
        }

        // return __frame
        init_body->block.stmts.push_back(make_return_stmt(make_ident_expr("__frame")));
        init_fn->body = std::move(init_body);
        out_decls.push_back(std::move(init_fn));

        // 2. Fungsi <name>__resume(<frame_type_name>* __coro) -> bool
        auto resume_fn = std::make_unique<Function>();
        resume_fn->name = std::make_unique<QualifiedName>();
        resume_fn->name->parts = {info.resume_fn_name};
        resume_fn->is_coroutine = false;
        resume_fn->return_types = make_bool_type();

        Function::Param self_param;
        self_param.name = "__coro";
        self_param.type = make_ptr_type(info.frame_type_name);
        resume_fn->params.push_back(std::move(self_param));

        auto resume_body = std::make_unique<Stmt>();
        resume_body->kind = Stmt::Kind::Block;

        std::unordered_set<std::string> frame_vars;
        for (const auto& p : info.params) frame_vars.insert(p.name);
        for (const auto& loc : info.locals) frame_vars.insert(loc.name);

        // Dispatch state: if (__coro->__state == k) { jump __coro_resume_after_k; }
        for (const auto& ys : info.yields) {
            auto cmp = std::make_unique<Expr>();
            cmp->kind = Expr::Kind::Binary;
            cmp->binary.op = BinaryOp::Eq;
            cmp->binary.lhs = make_arrow_field("__coro", "__state");
            cmp->binary.rhs = make_int_lit(ys.state_id);

            auto jump_blk = std::make_unique<Stmt>();
            jump_blk->kind = Stmt::Kind::Block;
            jump_blk->block.stmts.push_back(make_jump_stmt("__coro_resume_after_" + std::to_string(ys.state_id)));

            auto if_st = std::make_unique<Stmt>();
            if_st->kind = Stmt::Kind::If;
            if_st->if_stmt.cond = std::move(cmp);
            if_st->if_stmt.then_block = std::move(jump_blk);
            resume_body->block.stmts.push_back(std::move(if_st));
        }

        int next_yield_id = 1;
        if (orig_fn && orig_fn->body) {
            if (orig_fn->body->kind == Stmt::Kind::Block) {
                for (const auto& child : orig_fn->body->block.stmts) {
                    if (child) {
                        resume_body->block.stmts.push_back(
                            clone_and_lower_stmt(child.get(), frame_vars, next_yield_id)
                        );
                    }
                }
            } else {
                resume_body->block.stmts.push_back(
                    clone_and_lower_stmt(orig_fn->body.get(), frame_vars, next_yield_id)
                );
            }
        }

        // Akhir coroutine: __coro->__state = -1; return false;
        resume_body->block.stmts.push_back(make_field_assign_stmt("__coro", "__state", make_int_lit(-1)));
        resume_body->block.stmts.push_back(make_return_stmt(make_bool_lit(false)));

        resume_fn->body = std::move(resume_body);
        out_decls.push_back(std::move(resume_fn));
    }

    void rewrite_expr(Expr* expr) {
        if (!expr) return;

        if (expr->kind == Expr::Kind::Resume && expr->resume_expr.expr) {
            rewrite_expr(expr->resume_expr.expr.get());
            std::string call_name = infer_resume_callee(expr->resume_expr.expr.get());

            auto call_expr = std::make_unique<Expr>();
            call_expr->kind = Expr::Kind::Postfix;
            call_expr->file = expr->file;
            call_expr->line_start = expr->line_start;
            call_expr->column_start = expr->column_start;

            call_expr->postfix.base = make_ident_expr(call_name);

            Expr::PostfixOp call_op;
            call_op.kind = Expr::PostfixOp::Kind::Call;
            call_op.args.push_back(std::move(expr->resume_expr.expr));
            call_expr->postfix.ops.push_back(std::move(call_op));

            *expr = std::move(*call_expr);
            return;
        }

        switch (expr->kind) {
            case Expr::Kind::Group:
                rewrite_expr(expr->group.expr.get());
                break;
            case Expr::Kind::Unary:
                rewrite_expr(expr->unary.expr.get());
                break;
            case Expr::Kind::Binary:
                rewrite_expr(expr->binary.lhs.get());
                rewrite_expr(expr->binary.rhs.get());
                break;
            case Expr::Kind::Assign:
                rewrite_expr(expr->assign.lhs.get());
                rewrite_expr(expr->assign.rhs.get());
                break;
            case Expr::Kind::Ternary:
                rewrite_expr(expr->ternary.cond.get());
                rewrite_expr(expr->ternary.then_expr.get());
                rewrite_expr(expr->ternary.else_expr.get());
                break;
            case Expr::Kind::Cast:
                rewrite_expr(expr->cast.base.get());
                break;
            case Expr::Kind::Postfix: {
                rewrite_expr(expr->postfix.base.get());
                for (auto& op : expr->postfix.ops) {
                    if (op.index) rewrite_expr(op.index.get());
                    for (auto& a : op.args) rewrite_expr(a.get());
                }

                if (expr->postfix.base && expr->postfix.base->kind == Expr::Kind::Ident && expr->postfix.base->ident) {
                    std::string fn_name = qname_to_flat(expr->postfix.base->ident.get());
                    auto it = coros_.find(fn_name);
                    if (it != coros_.end() && !expr->postfix.ops.empty() &&
                        expr->postfix.ops.front().kind == Expr::PostfixOp::Kind::Call) {
                        expr->postfix.base->ident->parts = {it->second.init_fn_name};
                    }
                }
                break;
            }
            case Expr::Kind::Intrinsic:
                for (auto& a : expr->intrinsic.args) rewrite_expr(a.get());
                break;
            default:
                break;
        }
    }

    void rewrite_node(Node* node) {
        if (!node) return;

        if (auto* expr = dynamic_cast<Expr*>(node)) {
            rewrite_expr(expr);
            return;
        }

        if (auto* fn = dynamic_cast<Function*>(node)) {
            rewrite_node(fn->body.get());
            return;
        }

        if (auto* st = dynamic_cast<Stmt*>(node)) {
            switch (st->kind) {
                case Stmt::Kind::Block:
                    for (auto& s : st->block.stmts) rewrite_node(s.get());
                    break;
                case Stmt::Kind::VarDecl: {
                    std::string decl_frame_type;
                    if (st->var_decl.type && st->var_decl.type->base && !st->var_decl.type->base->parts.empty()) {
                        const std::string& bname = st->var_decl.type->base->parts.back();
                        if (frame_to_coro_.count(bname)) {
                            decl_frame_type = bname;
                        }
                    }

                    for (auto& item : st->var_decl.items) {
                        if (item.init) rewrite_expr(item.init.get());
                        for (auto& a : item.args) rewrite_expr(a.get());

                        if (!decl_frame_type.empty()) {
                            var_to_frame_type_[item.name] = decl_frame_type;
                        } else if (item.init && item.init->kind == Expr::Kind::Postfix &&
                                   item.init->postfix.base && item.init->postfix.base->kind == Expr::Kind::Ident &&
                                   item.init->postfix.base->ident && !item.init->postfix.base->ident->parts.empty()) {
                            const std::string& init_fn = item.init->postfix.base->ident->parts.back();
                            for (const auto& kv : coros_) {
                                if (kv.second.init_fn_name == init_fn) {
                                    var_to_frame_type_[item.name] = kv.second.frame_type_name;
                                    break;
                                }
                            }
                        }
                    }
                    break;
                }
                case Stmt::Kind::If:
                    rewrite_expr(st->if_stmt.cond.get());
                    rewrite_node(st->if_stmt.then_block.get());
                    for (auto& el : st->if_stmt.elifs) {
                        rewrite_expr(el.cond.get());
                        rewrite_node(el.block.get());
                    }
                    rewrite_node(st->if_stmt.else_block.get());
                    break;
                case Stmt::Kind::While:
                    rewrite_expr(st->while_stmt.cond.get());
                    rewrite_node(st->while_stmt.body.get());
                    break;
                case Stmt::Kind::DoStmt:
                    rewrite_node(st->do_stmt.body.get());
                    rewrite_expr(st->do_stmt.cond.get());
                    rewrite_node(st->do_stmt.catch_body.get());
                    break;
                case Stmt::Kind::ForIn:
                    rewrite_expr(st->for_in_stmt.iterable.get());
                    rewrite_expr(st->for_in_stmt.where_cond.get());
                    rewrite_node(st->for_in_stmt.body.get());
                    break;
                case Stmt::Kind::SwitchCase:
                    rewrite_expr(st->switch_stmt.expr.get());
                    for (auto& c : st->switch_stmt.cases) {
                        for (auto& v : c.values) rewrite_expr(v.get());
                        rewrite_node(c.body.get());
                    }
                    break;
                case Stmt::Kind::Unsafe:
                    rewrite_node(st->unsafe_stmt.stmt.get());
                    break;
                case Stmt::Kind::ExprStmt:
                    rewrite_expr(st->expr_stmt.get());
                    break;
                case Stmt::Kind::Return:
                    rewrite_expr(st->return_values.get());
                    break;
                default:
                    break;
            }
        }
    }

    std::string infer_resume_callee(const Expr* target) const {
        if (target && target->kind == Expr::Kind::Ident && target->ident && !target->ident->parts.empty()) {
            const std::string& var_name = target->ident->parts.back();
            auto vit = var_to_frame_type_.find(var_name);
            if (vit != var_to_frame_type_.end()) {
                auto fit = frame_to_coro_.find(vit->second);
                if (fit != frame_to_coro_.end()) {
                    auto cit = coros_.find(fit->second);
                    if (cit != coros_.end()) {
                        return cit->second.resume_fn_name;
                    }
                }
            }
        }

        if (coros_.size() == 1) {
            return coros_.begin()->second.resume_fn_name;
        }
        return "__coro_resume";
    }
};

void run(FileProgram* program) {
    CoroLowerer lowerer;
    lowerer.run(program);
}

} // namespace coro_lower

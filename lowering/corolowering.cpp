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
    std::string frame_type_name;   // T (misal: counter__CoroFrame)
    std::string init_fn_name;      // counter__init
    std::string resume_fn_name;    // counter__resume -> bool
    std::vector<ParamSlot> params;
    std::vector<LocalSlot> locals;
    std::vector<YieldSite> yields;
    const Type* ret_type = nullptr;
};

class CoroLowerer {
public:
    void run(FileProgram* program) {
        if (!program) return;

        // 1. Kumpulkan semua fungsi coroutine (is_coroutine == true)
        for (auto& decl : program->decls) {
            if (auto* fn = dynamic_cast<Function*>(decl.get())) {
                if (fn->is_coroutine) {
                    CoroInfo info = analyze_coroutine(fn);
                    std::string key = info.orig_name;
                    coros_[key] = std::move(info);
                    generate_frame_struct(program, coros_[key]);
                    generate_init_and_resume_stubs(program, coros_[key], fn);
                }
            } else if (auto* ns = dynamic_cast<NamespaceDecl*>(decl.get())) {
                run_in_items(ns->items);
            }
        }

        // 2. Rewrite ekspresi `resume expr` dan pemanggilan coroutine di seluruh program
        for (auto& decl : program->decls) {
            rewrite_node(decl.get());
        }
    }

private:
    std::unordered_map<std::string, CoroInfo> coros_;

    void run_in_items(std::vector<std::unique_ptr<Node>>& items) {
        for (auto& item : items) {
            if (auto* fn = dynamic_cast<Function*>(item.get())) {
                if (fn->is_coroutine) {
                    CoroInfo info = analyze_coroutine(fn);
                    std::string key = info.orig_name;
                    coros_[key] = std::move(info);
                }
            }
        }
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

    void generate_frame_struct(FileProgram* program, const CoroInfo& info) {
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

        program->decls.push_back(std::move(sdef));
    }

    void generate_init_and_resume_stubs(FileProgram* program, const CoroInfo& info, Function* orig_fn) {
        // 1. Fungsi <name>__init(params...) -> <frame_type_name>*
        auto init_fn = std::make_unique<Function>();
        init_fn->name = std::make_unique<QualifiedName>();
        init_fn->name->parts = {info.init_fn_name};
        init_fn->is_coroutine = false;

        auto ret_ptr = std::make_unique<Type>();
        ret_ptr->base = std::make_unique<QualifiedName>();
        ret_ptr->base->parts = {info.frame_type_name};
        TypeModifier ptr_mod;
        ptr_mod.kind = TypeModifier::Kind::Pointer;
        ret_ptr->modifiers.push_back(std::move(ptr_mod));
        init_fn->return_types = std::move(ret_ptr);

        for (const auto& p : info.params) {
            Function::Param cp;
            cp.name = p.name;
            cp.type = p.type ? clone_type(p.type) : make_int_type();
            init_fn->params.push_back(std::move(cp));
        }
        init_fn->body = std::make_unique<Stmt>();
        init_fn->body->kind = Stmt::Kind::Block;
        program->decls.push_back(std::move(init_fn));

        // 2. Fungsi <name>__resume(<frame_type_name>* __coro) -> bool
        auto resume_fn = std::make_unique<Function>();
        resume_fn->name = std::make_unique<QualifiedName>();
        resume_fn->name->parts = {info.resume_fn_name};
        resume_fn->is_coroutine = false;
        resume_fn->return_types = make_bool_type();

        Function::Param self_param;
        self_param.name = "__coro";
        auto self_t = std::make_unique<Type>();
        self_t->base = std::make_unique<QualifiedName>();
        self_t->base->parts = {info.frame_type_name};
        TypeModifier self_ptr;
        self_ptr.kind = TypeModifier::Kind::Pointer;
        self_t->modifiers.push_back(std::move(self_ptr));
        self_param.type = std::move(self_t);
        resume_fn->params.push_back(std::move(self_param));

        resume_fn->body = std::make_unique<Stmt>();
        resume_fn->body->kind = Stmt::Kind::Block;
        program->decls.push_back(std::move(resume_fn));

        (void)orig_fn;
    }

    void rewrite_node(Node* node) {
        if (!node) return;

        if (auto* expr = dynamic_cast<Expr*>(node)) {
            if (expr->kind == Expr::Kind::Resume && expr->resume_expr.expr) {
                rewrite_node(expr->resume_expr.expr.get());
                std::string call_name = infer_resume_callee(expr->resume_expr.expr.get());

                auto call_expr = std::make_unique<Expr>();
                call_expr->kind = Expr::Kind::Postfix;
                call_expr->file = expr->file;
                call_expr->line_start = expr->line_start;
                call_expr->column_start = expr->column_start;

                call_expr->postfix.base = std::make_unique<Expr>();
                call_expr->postfix.base->kind = Expr::Kind::Ident;
                call_expr->postfix.base->ident = std::make_unique<QualifiedName>();
                call_expr->postfix.base->ident->parts = {call_name};

                Expr::PostfixOp call_op;
                call_op.kind = Expr::PostfixOp::Kind::Call;
                call_op.args.push_back(std::move(expr->resume_expr.expr));
                call_expr->postfix.ops.push_back(std::move(call_op));

                *expr = std::move(*call_expr);
                return;
            }

            if (expr->kind == Expr::Kind::Postfix && expr->postfix.base &&
                expr->postfix.base->kind == Expr::Kind::Ident && expr->postfix.base->ident) {
                std::string fn_name = qname_to_flat(expr->postfix.base->ident.get());
                auto it = coros_.find(fn_name);
                if (it != coros_.end() && !expr->postfix.ops.empty() &&
                    expr->postfix.ops.front().kind == Expr::PostfixOp::Kind::Call) {
                    expr->postfix.base->ident->parts = {it->second.init_fn_name};
                }
            }
        }

        if (auto* st = dynamic_cast<Stmt*>(node)) {
            switch (st->kind) {
                case Stmt::Kind::Block:
                    for (auto& s : st->block.stmts) rewrite_node(s.get());
                    break;
                case Stmt::Kind::VarDecl:
                    for (auto& item : st->var_decl.items) {
                        if (item.init) rewrite_node(item.init.get());
                        for (auto& a : item.args) rewrite_node(a.get());
                    }
                    break;
                case Stmt::Kind::If:
                    if (st->if_stmt.cond) rewrite_node(st->if_stmt.cond.get());
                    if (st->if_stmt.then_block) rewrite_node(st->if_stmt.then_block.get());
                    for (auto& el : st->if_stmt.elifs) {
                        if (el.cond) rewrite_node(el.cond.get());
                        if (el.block) rewrite_node(el.block.get());
                    }
                    if (st->if_stmt.else_block) rewrite_node(st->if_stmt.else_block.get());
                    break;
                case Stmt::Kind::While:
                    if (st->while_stmt.cond) rewrite_node(st->while_stmt.cond.get());
                    if (st->while_stmt.body) rewrite_node(st->while_stmt.body.get());
                    break;
                case Stmt::Kind::ExprStmt:
                    if (st->expr_stmt) rewrite_node(st->expr_stmt.get());
                    break;
                case Stmt::Kind::Return:
                    if (st->return_values) rewrite_node(st->return_values.get());
                    break;
                default:
                    break;
            }
        }
    }

    std::string infer_resume_callee(const Expr* target) const {
        if (coros_.size() == 1) {
            return coros_.begin()->second.resume_fn_name;
        }
        (void)target;
        return "__coro_resume";
    }
};

void run(FileProgram* program) {
    coro_lower::CoroLowerer lowerer;
    lowerer.run(program);
}

} // namespace coro_lower

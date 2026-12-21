#include<Visitors/Visitors.hpp>
#include<IR/InterruptWarnings.hpp>
#include<IR/Optimizer.hpp>

namespace tky {
void CompilerPipeline::run(ParseResult& result, CompilerContext& context, bool generateCode) {
    if (context.errors.hasFailed()) return;
    SemanticAnalysisVisitor semantic; semantic.analyze(result, context);
    if (context.errors.hasFailed()) return;
    SymbolCollectorVisitor collector; collector.collect(result, context);
    if (context.errors.hasFailed()) return;
    if (!generateCode) return;
    context.validateDefinitions();
    if (context.errors.hasFailed()) return;
    IRGeneratorVisitor generator; generator.generate(result, context);
    if (context.errors.hasFailed()) return;
    warnInterruptStack(context);
    if (context.optimization == OptimizationLevel::O1 && !OptimizationPass{}.run(context)) return;
    FrameLayoutPass{}.run(context);
}
}

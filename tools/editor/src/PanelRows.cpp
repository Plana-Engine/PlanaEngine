#include "PanelRows.h"

namespace plana::editor {

const core::TypeDescriptor& EditorReportItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorReportItem>("One row of an Editor report page")
            .Field("Template", &EditorReportItem::Template)
            .Field("Label", &EditorReportItem::Label)
            .Field("Value", &EditorReportItem::Value)
            .Field("Third", &EditorReportItem::Third)
            .Field("Fourth", &EditorReportItem::Fourth)
            .Field("Fill", &EditorReportItem::Fill)
            .Field("Style", &EditorReportItem::Style)
            .Build();
    return Descriptor;
}

}  // namespace plana::editor

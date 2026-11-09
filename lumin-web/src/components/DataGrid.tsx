import { useMemo } from 'react';
import { AgGridReact } from 'ag-grid-react';
import type { ColDef, RowSelectionOptions } from 'ag-grid-community';

export type GridSelection = 'none' | 'single' | 'multiple';

export interface DataGridProps<T extends object> {
  columnDefs: ColDef<T>[];
  rowData: T[];
  selection?: GridSelection;
  onSelectionChanged?: (rows: T[]) => void;
  emptyText?: string;
}

const DEFAULT_COL_DEF: ColDef = {
  sortable: true,
  resizable: true,
  minWidth: 80,
};

export default function DataGrid<T extends object>({
  columnDefs,
  rowData,
  selection = 'none',
  onSelectionChanged,
  emptyText = '暂无数据',
}: DataGridProps<T>) {
  const rowSelection = useMemo<RowSelectionOptions | undefined>(() => {
    if (selection === 'multiple') {
      return { mode: 'multiRow', checkboxes: true, headerCheckbox: true, enableClickSelection: false };
    }
    if (selection === 'single') {
      return { mode: 'singleRow', enableClickSelection: true };
    }
    return undefined;
  }, [selection]);

  return (
    <div className="data-grid">
      <AgGridReact<T>
        rowData={rowData}
        columnDefs={columnDefs}
        defaultColDef={DEFAULT_COL_DEF}
        domLayout="autoHeight"
        suppressRowVirtualisation
        rowSelection={rowSelection}
        onSelectionChanged={(event) => {
          onSelectionChanged?.(event.api.getSelectedRows());
        }}
        localeText={{ noRowsToShow: emptyText }}
      />
    </div>
  );
}

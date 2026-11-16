import { useMemo } from 'react';
import { AgGridReact } from 'ag-grid-react';
import type { ColDef, GetRowIdFunc, RowSelectionOptions } from 'ag-grid-community';
import 'ag-grid-community/styles/ag-grid.css';
import 'ag-grid-community/styles/ag-theme-quartz.css';

export type GridSelection = 'none' | 'single' | 'multiple';

export interface DataGridProps<T extends object> {
  columnDefs: ColDef<T>[];
  rowData: T[];
  selection?: GridSelection;
  /** 行的稳定标识。状态变更时同一行才能就地刷新，而不是按行号复用旧单元格。 */
  getRowId?: GetRowIdFunc<T>;
  onSelectionChanged?: (rows: T[]) => void;
  onRowClicked?: (row: T) => void;
  emptyText?: string;
}

const DEFAULT_COL_DEF: ColDef = {
  sortable: true,
  resizable: true,
  flex: 1,
  minWidth: 64,
};

export default function DataGrid<T extends object>({
  columnDefs,
  rowData,
  selection = 'none',
  getRowId,
  onSelectionChanged,
  onRowClicked,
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
    <div className={`ag-theme-quartz data-grid${onRowClicked ? ' is-clickable' : ''}`}>
      <AgGridReact<T>
        rowData={rowData}
        columnDefs={columnDefs}
        defaultColDef={DEFAULT_COL_DEF}
        getRowId={getRowId}
        domLayout="autoHeight"
        suppressRowVirtualisation
        rowSelection={rowSelection}
        onSelectionChanged={(event) => {
          onSelectionChanged?.(event.api.getSelectedRows());
        }}
        onRowClicked={(event) => {
          if (event.data) {
            onRowClicked?.(event.data);
          }
        }}
        localeText={{ noRowsToShow: emptyText }}
      />
    </div>
  );
}
